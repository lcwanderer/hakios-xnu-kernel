/* SPDX-License-Identifier: APSL-2.0 */
/*
 * Pure C topology, boot-arg selection, and bounds-checked read-only SSC/ADSP
 * survey core for SM8950 ("venice", Xiaomi 18 M261DB) IMU bring-up.
 *
 * Strictly read-only & Hypervisor-safe:
 *   - Shared by kernel driver (src/imu.c) and host unit tests (test/).
 *   - Zero XNU-only headers, zero floating-point, zero dynamic allocations.
 *   - Records verified SM8950 DT / vendor_dlkm / ODM sensor registry facts:
 *       * Zero HLOS QUPv3 GENI IMU nodes across qupv3_id_1..4 + disabled hub
 *       * Primary 6-axis IMU is ST LSM6DSV behind ADSP/SLPI SSC SensorHub
 *         (adsp_pas@07000000, gpi_sscqup@08104000 active=0, SSC SE1 I3C 0x0a / I2C 0x6a)
 *   - Never permits touching unowned/clock-gated QUP SE MMIO or QDSP6SS MMIO.
 */
#ifndef _VENICE_IMU_CORE_H
#define _VENICE_IMU_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Verified SM8950 (android.fdt / uefi_dtb-0.dts) physical windows */
#define VENICE_IMU_ADSP_PAS_PHYS        UINT32_C(0x07000000) /* TZ/clock-gated QDSP6SS: NEVER map */
#define VENICE_IMU_SSC_QUP_GSI_PHYS     UINT32_C(0x08104000) /* SSC QUP GSI (active=0): NEVER map */
#define VENICE_IMU_TLMM_PHYS            UINT32_C(0x0f000000) /* Contains gpios-reserved / TUI VM pins */

#define VENICE_IMU_SMEM_PHYS            UINT32_C(0x82700000)
#define VENICE_IMU_SMEM_SIZE            UINT32_C(0x00400000)
#define VENICE_IMU_ADSP_MEM_PHYS        UINT32_C(0xa1400000) /* XPU/Hyp-locked non-HLOS DRAM: NEVER map */
#define VENICE_IMU_ADSP_MEM_SIZE        UINT32_C(0x05c00000)
#define VENICE_IMU_ADSP_DTB_PHYS        UINT32_C(0xa1380000) /* XPU/Hyp-locked non-HLOS DRAM: NEVER map */
#define VENICE_IMU_ADSP_DTB_SIZE        UINT32_C(0x00080000)
#define VENICE_IMU_CMD_DB_PHYS          UINT32_C(0x81c60000)
#define VENICE_IMU_CMD_DB_SIZE          UINT32_C(0x00020000)
#define VENICE_IMU_AOSS_QMP_PHYS        UINT32_C(0x0c300000)
#define VENICE_IMU_AOSS_QMP_SIZE        UINT32_C(0x00000400)
#define VENICE_IMU_QMP_MAGIC_REG        UINT32_C(0x00)
#define VENICE_IMU_QMP_VERSION_REG      UINT32_C(0x04)
#define VENICE_IMU_QMP_THEIR_LINK_REG   UINT32_C(0x0c)
#define VENICE_IMU_QMP_OUR_LINK_REG     UINT32_C(0x24)
#define VENICE_IMU_IPCC_PHYS            UINT32_C(0x01106000)
#define VENICE_IMU_IPCC_SIZE            UINT32_C(0x00001000)
#define VENICE_IMU_IPCC_REG_VER         UINT32_C(0x08)       /* Read-only version; NEVER read IPCC_RECEIVED (0x10) */
#define VENICE_IMU_XNU_PAGE_SIZE        UINT32_C(0x00004000)
#define VENICE_IMU_XNU_PAGE_MASK        UINT32_C(0x00003fff)

#define VENICE_IMU_QUP1_PHYS            UINT32_C(0x00ac0000)
#define VENICE_IMU_QUP2_PHYS            UINT32_C(0x008c0000)
#define VENICE_IMU_QUP3_PHYS            UINT32_C(0x019c0000)
#define VENICE_IMU_QUP4_PHYS            UINT32_C(0x01ac0000)
#define VENICE_IMU_I2C_HUB_PHYS         UINT32_C(0x009c0000) /* status = "disabled" in android.fdt */

/* Verified stock ODM IMU profile (odm/etc/sensors/config/sm8950_lsm6dsv_0.json) */
#define VENICE_IMU_CHIP_NAME            "LSM6DSV"
#define VENICE_IMU_LSM6DSV_WHO_AM_I     UINT8_C(0x70)
#define VENICE_IMU_SSC_BUS_INSTANCE     UINT8_C(1)
#define VENICE_IMU_SSC_BUS_TYPE_I2C     UINT8_C(0)
#define VENICE_IMU_SSC_BUS_TYPE_I3C     UINT8_C(3)
#define VENICE_IMU_I3C_ADDR             UINT8_C(0x0a)
#define VENICE_IMU_I2C_FALLBACK_ADDR    UINT8_C(0x6a)
#define VENICE_IMU_DRI_IRQ              UINT16_C(184)
#define VENICE_IMU_MIN_BUS_KHZ          UINT16_C(400)
#define VENICE_IMU_MAX_BUS_KHZ          UINT16_C(12500)
#define VENICE_IMU_MIN_ODR_HZ           UINT16_C(20)
#define VENICE_IMU_MAX_ODR_HZ           UINT16_C(500)

/* Verified stock persist registry secondary SSC sensors (Xiaomi 18 M261DB, r1015/r1016 live-verified) */
#define VENICE_ALS_CHIP_NAME            "TCS3425"
#define VENICE_ALS_FRONT_CHIP_NAME      "TCS3760"
#define VENICE_ALS_SSC_BUS_INSTANCE     UINT8_C(6)
#define VENICE_ALS_I2C_ADDR             UINT8_C(0x39) /* slave_config=57, is_dri=0, L1B_E0/L11B_E0 */
#define VENICE_ALS_DRI_IRQ              UINT16_C(226)
#define VENICE_MAG_CHIP_NAME            "AK0991x"
#define VENICE_MAG_SSC_BUS_INSTANCE     UINT8_C(6)
#define VENICE_MAG_I2C_ADDR             UINT8_C(0x0e) /* slave_config=14, orient=+x,+y,+z, L1B_E0/L11B_E0 */
#define VENICE_MAG_DRI_IRQ              UINT16_C(226)
#define VENICE_PROX_CHIP_NAME           "oem_proximity"
#define VENICE_BARO_CHIP_NAME           "BMP5"
#define VENICE_BARO_MIN_MHPA            INT32_C(300000)  /* 300.000 hPa sanity lower bound */
#define VENICE_BARO_MAX_MHPA            INT32_C(1200000) /* 1200.000 hPa sanity upper bound */
#define VENICE_PICKUP_TYPE              "pickup"
#define VENICE_STEP_COUNTER_TYPE        "step_counter"

#define VENICE_IMU_DEFAULT_ODR_HZ       UINT32_C(10)
#define VENICE_IMU_BOOST_ODR_50_HZ      UINT32_C(50)
#define VENICE_IMU_BOOST_ODR_60_HZ      UINT32_C(60)

/* SMEM / ADSP constants matching Linux & upstream adsp.c */
#define VENICE_IMU_PAS_ELF_MAGIC        UINT32_C(0x464c457f) /* "\x7fELF" LE */
#define VENICE_IMU_PAS_DTB_MAGIC        UINT32_C(0xedfe0dd0) /* 0xd00dfeed BE stored in LE */
#define VENICE_IMU_QMP_MAGIC_VAL        UINT32_C(0x4d41494c) /* "LIAM" */

#define VENICE_IMU_SMEM_US              UINT16_C(0)
#define VENICE_IMU_SMEM_ADSP            UINT16_C(2)
#define VENICE_IMU_SMEM_GLOBAL          UINT16_C(0xfffe)
#define VENICE_IMU_SMEM_CANARY          UINT16_C(0xa5a5)
#define VENICE_IMU_SMEM_TABLE_SIZE      UINT32_C(0x1000)
#define VENICE_IMU_SMEM_MOST_PARTS      UINT32_C(64)

#define VENICE_IMU_ITEM_SMP2P_THEIRS    UINT32_C(443)
#define VENICE_IMU_ITEM_SMP2P_OURS      UINT32_C(429)
#define VENICE_IMU_ITEM_CRASH_REASON    UINT32_C(423)
#define VENICE_IMU_ITEM_GLINK_DESC      UINT32_C(478)
#define VENICE_IMU_ITEM_GLINK_TX        UINT32_C(479)
#define VENICE_IMU_ITEM_GLINK_RX        UINT32_C(480)
#define VENICE_IMU_SMP2P_MAGIC          UINT32_C(0x504d5324) /* "$SMP" */

struct venice_imu_topology {
	const char *soc;
	const char *board;
	const char *chip_name;
	const char *owner;
	uint8_t who_am_i;
	uint8_t hlos_qup_wrappers;
	uint8_t hlos_i2c_hub_disabled;
	uint8_t hlos_imu_nodes;
	uint8_t ssc_bus_instance;
	uint8_t ssc_bus_type;
	uint8_t i3c_addr;
	uint8_t i2c_fallback_addr;
	uint16_t dri_irq;
	uint16_t min_bus_khz;
	uint16_t max_bus_khz;
	uint16_t min_odr_hz;
	uint16_t max_odr_hz;
	int8_t orient_sign[3];          /* {-1, -1, +1} corresponding to ["-x", "-y", "+z"] */
	uint32_t ssc_gsi_pa;
	uint32_t adsp_pas_pa;
};

struct venice_imu_smem_status {
	bool toc_ok;
	uint32_t toc_version;
	uint32_t toc_count;
	bool prt_ok;
	uint32_t part_off;
	uint32_t part_sz;
	uint32_t items_cnt;
	bool smp_in_ok;
	uint32_t smp_in_valid;
	uint32_t smp_in_flags;
	uint32_t smp_in_state;
	bool smp_out_ok;
	uint32_t crash_sz;
	bool glink_ok;
	uint32_t glink_desc_at;
	uint32_t glink_tx_sz;
	uint32_t glink_rx_sz;
	uint32_t glink_marks[4];
	uint32_t glink_rx_unread;
	bool adsp_live;
	char crash_excerpt[48];
	char glink_rx_peek[64];
};

struct venice_imu_probe_status {
	uint32_t mode;
	bool clamped;
	bool cmd_db_ok;
	bool qmp_queried;
	uint32_t qmp_magic;
	uint32_t qmp_ver;
	uint32_t qmp_their_link;
	uint32_t qmp_our_link;
	uint32_t ipcc_ver;
	struct venice_imu_smem_status smem;
};

struct venice_imu_smem_table_entry {
	uint32_t offset, size, flags;
	uint16_t host0, host1;
	uint32_t cacheline, reserved[7];
};

struct venice_imu_smem_table {
	uint8_t magic[4];
	uint32_t version, count, reserved[5];
};

struct venice_imu_smem_partition {
	uint8_t magic[4];
	uint16_t host0, host1;
	uint32_t size, free_uncached, free_cached, reserved[3];
};

struct venice_imu_smem_entry {
	uint16_t canary, item;
	uint32_t size;
	uint16_t padding_data, padding_header;
	uint32_t reserved;
};

struct venice_imu_smp2p {
	uint32_t magic;
	uint32_t version;
	uint16_t local, remote, total, valid;
	uint32_t flags;
	struct {
		char name[16];
		uint32_t value;
	} entry[16];
};

struct venice_imu_cmd_db_hdr {
	uint32_t version;
	uint8_t magic[4];
};

static inline struct venice_imu_topology __attribute__((unused))
venice_imu_venice_topology(void)
{
	struct venice_imu_topology topo;

	memset(&topo, 0, sizeof(topo));
	topo.soc = "sm8950";
	topo.board = "venice";
	topo.chip_name = VENICE_IMU_CHIP_NAME;
	topo.owner = "adsp_ssc";
	topo.who_am_i = VENICE_IMU_LSM6DSV_WHO_AM_I;
	topo.hlos_qup_wrappers = 4u;
	topo.hlos_i2c_hub_disabled = 1u;
	topo.hlos_imu_nodes = 0u;
	topo.ssc_bus_instance = VENICE_IMU_SSC_BUS_INSTANCE;
	topo.ssc_bus_type = VENICE_IMU_SSC_BUS_TYPE_I3C;
	topo.i3c_addr = VENICE_IMU_I3C_ADDR;
	topo.i2c_fallback_addr = VENICE_IMU_I2C_FALLBACK_ADDR;
	topo.dri_irq = VENICE_IMU_DRI_IRQ;
	topo.min_bus_khz = VENICE_IMU_MIN_BUS_KHZ;
	topo.max_bus_khz = VENICE_IMU_MAX_BUS_KHZ;
	topo.min_odr_hz = VENICE_IMU_MIN_ODR_HZ;
	topo.max_odr_hz = VENICE_IMU_MAX_ODR_HZ;
	topo.orient_sign[0] = -1;
	topo.orient_sign[1] = -1;
	topo.orient_sign[2] = 1;
	topo.ssc_gsi_pa = VENICE_IMU_SSC_QUP_GSI_PHYS;
	topo.adsp_pas_pa = VENICE_IMU_ADSP_PAS_PHYS;
	return topo;
}

static inline bool __attribute__((unused))
venice_imu_is_sm8950(const char *soc)
{
	return soc != NULL && strcmp(soc, "sm8950") == 0;
}

/*
 * Safe opt-in accel/gyro ODR selection for boot-arg imu_hz=50|60.
 * Preserves the conservative 10 Hz default unless explicitly set to 50 or 60.
 */
static inline uint32_t __attribute__((unused))
venice_imu_select_odr_hz(bool has_arg, uint32_t requested_hz, bool *fallback_out)
{
	if (fallback_out != NULL) {
		*fallback_out = false;
	}
	if (!has_arg || requested_hz == 0u || requested_hz == VENICE_IMU_DEFAULT_ODR_HZ) {
		return VENICE_IMU_DEFAULT_ODR_HZ;
	}
	if (requested_hz == VENICE_IMU_BOOST_ODR_50_HZ || requested_hz == VENICE_IMU_BOOST_ODR_60_HZ) {
		return requested_hz;
	}
	if (fallback_out != NULL) {
		*fallback_out = true;
	}
	return VENICE_IMU_DEFAULT_ODR_HZ;
}

/* Pure integer IEEE-754 single-precision float bits for supported SSC sample rates. */
static inline uint32_t __attribute__((unused))
venice_imu_odr_rate_bits(uint32_t odr_hz)
{
	if (odr_hz == VENICE_IMU_BOOST_ODR_60_HZ) {
		return UINT32_C(0x42700000); /* 60.0f */
	}
	if (odr_hz == VENICE_IMU_BOOST_ODR_50_HZ) {
		return UINT32_C(0x42480000); /* 50.0f */
	}
	return UINT32_C(0x41200000); /* 10.0f safe default */
}

/*
 * Strict default-0 policy:
 *   - Both absent or 0 -> 0 (100% no-op).
 *   - Explicit imu=0 suppresses unless imu is absent and sensors > 0.
 *   - Either imu=N or sensors=N (>0) enables the requested mode.
 */
static inline uint32_t __attribute__((unused))
venice_imu_select_mode(bool sensors_present, uint32_t sensors_val, bool imu_present, uint32_t imu_val)
{
	if (imu_present) {
		if (imu_val != 0u) {
			return imu_val;
		}
		return 0u;
	}
	if (sensors_present && sensors_val != 0u) {
		return sensors_val;
	}
	return 0u;
}

static inline uint32_t __attribute__((unused))
venice_imu_clamp_level(uint32_t requested, bool sm8950, bool *clamped_out)
{
	if (clamped_out != NULL) {
		*clamped_out = false;
	}
	if (requested == 0u) {
		return 0u;
	}
	if (sm8950 && requested > 2u && clamped_out != NULL) {
		*clamped_out = true;
	}
	return requested > 2u ? 2u : requested;
}

static inline bool __attribute__((unused))
venice_imu_peek(const volatile uint8_t *base, uint32_t area_size, uint64_t offset, void *dst, uint32_t len)
{
	uint8_t *out = (uint8_t *)dst;
	uint32_t i = 0u;

	if (base == NULL || dst == NULL || offset > area_size || len > area_size - offset) {
		return false;
	}
	if (len == 0u) {
		return true;
	}
	if (((uintptr_t)base & 3u) == 0u) {
		const volatile uint32_t *base32 = (const volatile uint32_t *)(const volatile void *)base;
		uint32_t off = (uint32_t)offset;
		while (i < len) {
			uint32_t cur = off + i;
			uint32_t word_off = cur & ~3u;
			uint32_t byte_in_word = cur & 3u;
			if (word_off + 4u <= area_size) {
				uint32_t w = base32[word_off >> 2];
				uint32_t take = 4u - byte_in_word;
				if (take > len - i) {
					take = len - i;
				}
				for (uint32_t k = 0u; k < take; k++) {
					out[i + k] = (uint8_t)((w >> (8u * (byte_in_word + k))) & 0xffu);
				}
				i += take;
				continue;
			}
			out[i] = base[cur];
			i++;
		}
		return true;
	}
	for (; i < len; i++) {
		out[i] = base[offset + i];
	}
	return true;
}

static inline bool __attribute__((unused))
venice_imu_eval_cmd_db(const volatile uint8_t *base, uint32_t area_size)
{
	struct venice_imu_cmd_db_hdr hdr;

	if (!venice_imu_peek(base, area_size, 0u, &hdr, sizeof(hdr))) {
		return false;
	}
	return hdr.magic[0] == 0xdbu && hdr.magic[1] == 0x30u && hdr.magic[2] == 0x03u && hdr.magic[3] == 0x0cu;
}

static inline uint32_t __attribute__((unused))
venice_imu_smem_find_item(const volatile uint8_t *at, uint32_t area_size, uint32_t partition, uint32_t cacheline,
    uint32_t want, uint32_t *out_size, uint32_t *out_total_items)
{
	struct venice_imu_smem_partition hdr;
	struct venice_imu_smem_entry ent;
	uint32_t at_off, step_back, found_off = 0u, found_sz = 0u, count = 0u;

	if (out_size != NULL) {
		*out_size = 0u;
	}
	if (out_total_items != NULL) {
		*out_total_items = 0u;
	}
	if (partition == 0u || !venice_imu_peek(at, area_size, partition, &hdr, sizeof(hdr)) ||
	    hdr.free_uncached > hdr.size || hdr.free_cached > hdr.size ||
	    (uint64_t)partition + hdr.size > area_size) {
		return 0u;
	}
	/* Uncached bottom-up entries */
	for (at_off = (uint32_t)sizeof(hdr); at_off <= hdr.free_uncached && sizeof(ent) <= hdr.free_uncached - at_off;) {
		if (!venice_imu_peek(at, area_size, (uint64_t)partition + at_off, &ent, sizeof(ent)) ||
		    ent.canary != VENICE_IMU_SMEM_CANARY || ent.size > hdr.size || ent.padding_data > ent.size ||
		    (uint64_t)at_off + sizeof(ent) + ent.padding_header + ent.size > hdr.free_uncached) {
			break;
		}
		if (found_off == 0u && ent.item == want) {
			found_off = partition + at_off + (uint32_t)sizeof(ent) + ent.padding_header;
			found_sz = ent.size - ent.padding_data;
		}
		count++;
		at_off += (uint32_t)sizeof(ent) + ent.padding_header + ent.size;
	}
	/* Cached top-down entries */
	if (cacheline != 0u && (cacheline & (cacheline - 1u)) == 0u) {
		uint64_t raw_step = (uint64_t)sizeof(ent) + cacheline - 1u;
		step_back = (uint32_t)(raw_step & ~(uint64_t)(cacheline - 1u));
		if (step_back != 0u && hdr.size >= step_back) {
			for (at_off = hdr.size - step_back; at_off > hdr.free_cached && at_off < hdr.size;) {
				if (!venice_imu_peek(at, area_size, (uint64_t)partition + at_off, &ent, sizeof(ent)) ||
				    ent.canary != VENICE_IMU_SMEM_CANARY || ent.size > at_off || ent.padding_data > ent.size ||
				    at_off - ent.size < hdr.free_cached) {
					break;
				}
				if (found_off == 0u && ent.item == want) {
					found_off = partition + at_off - ent.size;
					found_sz = ent.size - ent.padding_data;
				}
				count++;
				if ((uint64_t)ent.size + step_back > at_off) {
					break;
				}
				at_off -= ent.size + step_back;
			}
		}
	}
	if (out_total_items != NULL) {
		*out_total_items = count;
	}
	if (out_size != NULL) {
		*out_size = found_sz;
	}
	return found_off;
}

static inline uint32_t __attribute__((unused))
venice_imu_smem_find_partition(const volatile uint8_t *at, uint32_t area_size, uint16_t host_a, uint16_t host_b,
    uint32_t *out_cacheline, uint32_t *out_size)
{
	struct venice_imu_smem_table toc;
	struct venice_imu_smem_table_entry entry;
	struct venice_imu_smem_partition hdr;
	uint32_t table_at;

	if (area_size < VENICE_IMU_SMEM_TABLE_SIZE) {
		return 0u;
	}
	table_at = area_size - VENICE_IMU_SMEM_TABLE_SIZE;
	if (!venice_imu_peek(at, area_size, table_at, &toc, sizeof(toc)) ||
	    memcmp(toc.magic, "$TOC", 4) != 0 || toc.version != 1u || toc.count > VENICE_IMU_SMEM_MOST_PARTS) {
		return 0u;
	}
	for (uint32_t i = 0; i < toc.count; i++) {
		uint64_t ent_off = (uint64_t)table_at + sizeof(toc) + (uint64_t)i * sizeof(entry);

		if (!venice_imu_peek(at, area_size, ent_off, &entry, sizeof(entry)) ||
		    entry.offset == 0u || entry.size == 0u) {
			continue;
		}
		if (!((entry.host0 == host_a && entry.host1 == host_b) ||
		    (entry.host0 == host_b && entry.host1 == host_a))) {
			continue;
		}
		if ((uint64_t)entry.offset + entry.size > table_at ||
		    !venice_imu_peek(at, area_size, entry.offset, &hdr, sizeof(hdr)) ||
		    memcmp(hdr.magic, "$PRT", 4) != 0 || hdr.size != entry.size) {
			return 0u;
		}
		if (out_cacheline != NULL) {
			*out_cacheline = entry.cacheline;
		}
		if (out_size != NULL) {
			*out_size = entry.size;
		}
		return entry.offset;
	}
	return 0u;
}

static inline uint32_t __attribute__((unused))
venice_imu_smem_lookup_item(const volatile uint8_t *at, uint32_t area_size, uint32_t item, uint32_t *out_size)
{
	const uint16_t pairs[2][2] = {
		{ VENICE_IMU_SMEM_US, VENICE_IMU_SMEM_ADSP },
		{ VENICE_IMU_SMEM_GLOBAL, VENICE_IMU_SMEM_GLOBAL },
	};

	for (unsigned i = 0; i < 2; i++) {
		uint32_t cacheline = 0u, part_sz = 0u;
		uint32_t part = venice_imu_smem_find_partition(at, area_size, pairs[i][0], pairs[i][1], &cacheline, &part_sz);
		uint32_t off = venice_imu_smem_find_item(at, area_size, part, cacheline, item, out_size, NULL);
		if (off != 0u) {
			return off;
		}
	}
	if (out_size != NULL) {
		*out_size = 0u;
	}
	return 0u;
}

static inline void __attribute__((unused))
venice_imu_peek_glink_rx(const volatile uint8_t *smem_at, uint32_t smem_size, uint32_t rx_off, uint32_t rx_sz,
    uint32_t tail, uint32_t head, struct venice_imu_smem_status *out)
{
	uint32_t cursor = tail;
	size_t pos = 0u;

	out->glink_rx_peek[0] = '-';
	out->glink_rx_peek[1] = '\0';
	if (rx_sz < 1024u || (rx_sz & 7u) != 0u || head >= rx_sz || tail >= rx_sz) {
		return;
	}
	out->glink_rx_unread = head >= tail ? head - tail : rx_sz - tail + head;
	for (uint32_t n = 0u; n < 6u; n++) {
		uint32_t unread = head >= cursor ? head - cursor : rx_sz - cursor + head;
		if (unread < 8u) {
			break;
		}
		uint8_t hdr[8];
		for (uint32_t i = 0u; i < 8u; i++) {
			uint32_t qidx = (cursor + i) % rx_sz;
			uint8_t b = 0u;
			if (!venice_imu_peek(smem_at, smem_size, (uint64_t)rx_off + qidx, &b, 1u)) {
				return;
			}
			hdr[i] = b;
		}
		uint16_t cmd = (uint16_t)((uint16_t)hdr[0] | ((uint16_t)hdr[1] << 8));
		uint16_t p1 = (uint16_t)((uint16_t)hdr[2] | ((uint16_t)hdr[3] << 8));
		uint32_t p2 = (uint32_t)hdr[4] | ((uint32_t)hdr[5] << 8) | ((uint32_t)hdr[6] << 16) | ((uint32_t)hdr[7] << 24);
		uint64_t whole = 8u;
		if (cmd == 2u) { /* GLINK_OPEN */
			whole += p2;
		} else if (cmd == 5u) { /* GLINK_INTENT */
			whole += 8ull * p2;
		} else if (cmd == 9u || cmd == 12u) { /* GLINK_DATA / DATA_MORE */
			if (unread < 16u) {
				break;
			}
			uint8_t pw[4] = { 0, 0, 0, 0 };
			for (uint32_t i = 0u; i < 4u; i++) {
				uint32_t qidx = (cursor + 8u + i) % rx_sz;
				if (!venice_imu_peek(smem_at, smem_size, (uint64_t)rx_off + qidx, &pw[i], 1u)) {
					return;
				}
			}
			uint32_t piece = (uint32_t)pw[0] | ((uint32_t)pw[1] << 8) | ((uint32_t)pw[2] << 16) | ((uint32_t)pw[3] << 24);
			whole = 16ull + piece;
		}
		whole = (whole + 7ull) & ~7ull;
		if (whole < 8ull || whole > rx_sz - 8u || unread < whole) {
			break;
		}
		if (pos > 0u && pos + 2u < sizeof(out->glink_rx_peek)) {
			out->glink_rx_peek[pos++] = '|';
		}
		const char *tag = NULL;
		char cname[24];
		if (cmd == 0u) tag = "ver";
		else if (cmd == 1u) tag = "vack";
		else if (cmd == 2u) {
			uint32_t clen = p2 < sizeof(cname) - 1u ? p2 : (uint32_t)(sizeof(cname) - 1u);
			memset(cname, 0, sizeof(cname));
			for (uint32_t i = 0u; i < clen; i++) {
				uint32_t qidx = (cursor + 8u + i) % rx_sz;
				uint8_t ch = 0u;
				(void)venice_imu_peek(smem_at, smem_size, (uint64_t)rx_off + qidx, &ch, 1u);
				cname[i] = (ch >= 0x20u && ch <= 0x7eu) ? (char)ch : (ch == 0u ? '\0' : '?');
			}
			tag = cname;
		} else {
			tag = "msg";
		}
		(void)p1;
		if (cmd == 2u && pos + 6u < sizeof(out->glink_rx_peek)) {
			const char *pfx = "open(";
			for (size_t k = 0u; pfx[k] != '\0' && pos + 2u < sizeof(out->glink_rx_peek); k++) {
				out->glink_rx_peek[pos++] = pfx[k];
			}
			for (size_t k = 0u; tag[k] != '\0' && pos + 2u < sizeof(out->glink_rx_peek); k++) {
				out->glink_rx_peek[pos++] = tag[k];
			}
			out->glink_rx_peek[pos++] = ')';
		} else if (tag != NULL) {
			for (size_t k = 0u; tag[k] != '\0' && pos + 1u < sizeof(out->glink_rx_peek); k++) {
				out->glink_rx_peek[pos++] = tag[k];
			}
		}
		out->glink_rx_peek[pos] = '\0';
		cursor = (uint32_t)((cursor + whole) % rx_sz);
		if (pos + 4u >= sizeof(out->glink_rx_peek)) {
			break;
		}
	}
}

static inline void __attribute__((unused))
venice_imu_eval_smem(const volatile uint8_t *smem_at, uint32_t smem_size, struct venice_imu_smem_status *out)
{
	struct venice_imu_smem_table toc;
	struct venice_imu_smem_partition prt;
	uint32_t cacheline = 0u, part_sz = 0u, part_off = 0u;

	memset(out, 0, sizeof(*out));
	out->glink_rx_peek[0] = '-';
	out->glink_rx_peek[1] = '\0';
	if (smem_at == NULL || smem_size < VENICE_IMU_SMEM_TABLE_SIZE) {
		return;
	}
	memset(&toc, 0, sizeof(toc));
	if (!venice_imu_peek(smem_at, smem_size, smem_size - VENICE_IMU_SMEM_TABLE_SIZE, &toc, sizeof(toc)) ||
	    memcmp(toc.magic, "$TOC", 4) != 0) {
		return;
	}
	out->toc_ok = true;
	out->toc_version = toc.version;
	out->toc_count = toc.count;

	part_off = venice_imu_smem_find_partition(smem_at, smem_size, VENICE_IMU_SMEM_US, VENICE_IMU_SMEM_ADSP,
	    &cacheline, &part_sz);
	if (part_off != 0u && venice_imu_peek(smem_at, smem_size, part_off, &prt, sizeof(prt))) {
		out->prt_ok = true;
		out->part_off = part_off;
		out->part_sz = part_sz;
		(void)venice_imu_smem_find_item(smem_at, smem_size, part_off, cacheline, 0xffffffffu, NULL, &out->items_cnt);
	}

	uint32_t smp_theirs_sz = 0u;
	uint32_t smp_theirs_at = venice_imu_smem_lookup_item(smem_at, smem_size, VENICE_IMU_ITEM_SMP2P_THEIRS, &smp_theirs_sz);
	uint32_t smp_ours_sz = 0u;
	uint32_t smp_ours_at = venice_imu_smem_lookup_item(smem_at, smem_size, VENICE_IMU_ITEM_SMP2P_OURS, &smp_ours_sz);
	uint32_t crash_sz = 0u;
	uint32_t crash_at = venice_imu_smem_lookup_item(smem_at, smem_size, VENICE_IMU_ITEM_CRASH_REASON, &crash_sz);
	uint32_t glink_desc_sz = 0u;
	uint32_t glink_desc_at = venice_imu_smem_lookup_item(smem_at, smem_size, VENICE_IMU_ITEM_GLINK_DESC, &glink_desc_sz);
	uint32_t glink_tx_sz = 0u;
	uint32_t glink_tx_at = venice_imu_smem_lookup_item(smem_at, smem_size, VENICE_IMU_ITEM_GLINK_TX, &glink_tx_sz);
	uint32_t glink_rx_sz = 0u;
	uint32_t glink_rx_at = venice_imu_smem_lookup_item(smem_at, smem_size, VENICE_IMU_ITEM_GLINK_RX, &glink_rx_sz);

	out->smp_out_ok = (smp_ours_at != 0u && smp_ours_sz > 0u);
	out->crash_sz = crash_at != 0u ? crash_sz : 0u;
	out->glink_desc_at = glink_desc_at;
	out->glink_tx_sz = glink_tx_sz;
	out->glink_rx_sz = glink_rx_sz;

	if (crash_at != 0u && crash_sz > 0u) {
		uint32_t cpy = crash_sz < sizeof(out->crash_excerpt) - 1u ? crash_sz : (uint32_t)(sizeof(out->crash_excerpt) - 1u);
		if (venice_imu_peek(smem_at, smem_size, crash_at, out->crash_excerpt, cpy)) {
			for (uint32_t i = 0u; i < cpy; i++) {
				uint8_t c = (uint8_t)out->crash_excerpt[i];
				if (c == 0u) {
					break;
				}
				if (c < 0x20u || c > 0x7eu) {
					out->crash_excerpt[i] = '?';
				}
			}
			out->crash_excerpt[cpy] = '\0';
		}
	}

	if (smp_theirs_at != 0u && smp_theirs_sz >= sizeof(struct venice_imu_smp2p)) {
		struct venice_imu_smp2p smp;
		if (venice_imu_peek(smem_at, smem_size, smp_theirs_at, &smp, sizeof(smp)) &&
		    smp.magic == VENICE_IMU_SMP2P_MAGIC) {
			int idx = -1;
			out->smp_in_ok = true;
			out->smp_in_valid = smp.valid;
			out->smp_in_flags = smp.flags;
			for (unsigned i = 0; i < smp.valid && i < 16u; i++) {
				if (strncmp(smp.entry[i].name, "slave-kernel", sizeof(smp.entry[i].name)) == 0) {
					idx = (int)i;
					break;
				}
			}
			if (idx >= 0) {
				out->smp_in_state = smp.entry[idx].value;
			} else if (smp.valid > 0u) {
				out->smp_in_state = smp.entry[0].value;
			}
			out->adsp_live = ((out->smp_in_state & 0x1u) != 0u) && ((out->smp_in_state & 0x2u) == 0u);
		}
	}

	if (glink_desc_at != 0u && glink_desc_sz >= sizeof(out->glink_marks) &&
	    venice_imu_peek(smem_at, smem_size, glink_desc_at, out->glink_marks, sizeof(out->glink_marks))) {
		out->glink_ok = (glink_tx_at != 0u && glink_rx_at != 0u);
		if (out->glink_ok) {
			venice_imu_peek_glink_rx(smem_at, smem_size, glink_rx_at, glink_rx_sz,
			    out->glink_marks[2], out->glink_marks[3], out);
		}
	}
}

#endif /* _VENICE_IMU_CORE_H */
