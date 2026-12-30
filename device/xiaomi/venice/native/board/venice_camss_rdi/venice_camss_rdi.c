/* SPDX-License-Identifier: APSL-2.0 */
/*
 * xnu-venice-p4-camss-rdi-v1: Freestanding SM8950 qcom-camss RDI driver prototype.
 *
 * Pure integer C11:
 *   - zero floating point / SIMD / NEON
 *   - zero dynamic allocation
 *   - zero dc zva / libc calls
 *   - strict DMA bounds & overflow validation
 *   - deterministic ping-pong handoff & clean quiesce
 */
#include "venice_camss_rdi.h"

/* Freestanding-safe byte copy/zero (no builtin memset/memcpy emission) */
static void camss_memzero(void *dst, size_t n) {
    volatile uint8_t *p = (volatile uint8_t *)dst;
    for (size_t i = 0; i < n; i++) {
        p[i] = 0;
    }
}

static void camss_copy_cstr(char *dst, size_t cap, const char *src) {
    if (cap == 0) {
        return;
    }
    size_t i = 0;
    if (src != NULL) {
        while (i + 1u < cap && src[i] != '\0') {
            dst[i] = src[i];
            i++;
        }
    }
    while (i < cap) {
        dst[i] = '\0';
        i++;
    }
}

static int camss_io_valid(const struct camss_io_ops *io) {
    return io != NULL && io->read32 != NULL && io->write32 != NULL;
}

static void camss_dsb(const struct camss_io_ops *io) {
    if (io->dsb != NULL) {
        io->dsb(io->ctx);
    }
}

static void camss_udelay(const struct camss_io_ops *io, uint32_t us) {
    if (io->udelay != NULL) {
        io->udelay(io->ctx, us);
    }
}

/* =========================================================================
 * DT Sensor Table (verified from inputs/xiaomi/dt/vendor_boot-0-merged.dts)
 * ========================================================================= */
static const struct venice_sensor_dt_info g_venice_sensors[VENICE_SENSOR_COUNT] = {
    {
        .cell_index = 0,
        .i2c_bus_num = 14,
        .i2c_addr_7bit = 0x10,
        .csiphy_index = 3,
        .mclk_tlmm_gpio = 90,   /* 0x5a CAMIF_MCLK1 */
        .reset_tlmm_gpio = 73,  /* 0x49 CAM_RESET */
        .is_front = 0,
        .aon_camera_id = 0xff,
        .roll_deg = 90,         /* 0x5a */
        .yaw_deg = 180,         /* 0xb4 */
        .mclk_hz = 19200000u,   /* 0x124f800 */
        .i2c_base = VENICE_I2C14_BASE,
        .csiphy_base = VENICE_CAM_CSIPHY3_BASE,
        .csiphy_espi_intid = VENICE_CAM_CSIPHY3_IRQ,
        .role = "rear_wide",
    },
    {
        .cell_index = 1,
        .i2c_bus_num = 9,
        .i2c_addr_7bit = 0x10,
        .csiphy_index = 4,
        .mclk_tlmm_gpio = 93,   /* 0x5d CAMIF_MCLK4 */
        .reset_tlmm_gpio = 7,   /* 0x07 CAM_RESET4 */
        .is_front = 1,
        .aon_camera_id = 0,
        .roll_deg = 270,        /* 0x10e */
        .yaw_deg = 0,
        .mclk_hz = 19200000u,
        .i2c_base = VENICE_I2C9_BASE,
        .csiphy_base = VENICE_CAM_CSIPHY4_BASE,
        .csiphy_espi_intid = VENICE_CAM_CSIPHY4_IRQ,
        .role = "front",
    },
    {
        .cell_index = 2,
        .i2c_bus_num = 8,
        .i2c_addr_7bit = 0x36,
        .csiphy_index = 2,
        .mclk_tlmm_gpio = 91,   /* 0x5b CAMIF_MCLK2 */
        .reset_tlmm_gpio = 3,   /* 0x03 CAM_RESET2 */
        .is_front = 0,
        .aon_camera_id = 1,
        .roll_deg = 90,
        .yaw_deg = 180,
        .mclk_hz = 19200000u,
        .i2c_base = VENICE_I2C8_BASE,
        .csiphy_base = VENICE_CAM_CSIPHY2_BASE,
        .csiphy_espi_intid = VENICE_CAM_CSIPHY2_IRQ,
        .role = "rear_ultrawide",
    },
    {
        .cell_index = 3,
        .i2c_bus_num = 15,
        .i2c_addr_7bit = 0x2d,
        .csiphy_index = 1,
        .mclk_tlmm_gpio = 92,   /* 0x5c CAMIF_MCLK3 */
        .reset_tlmm_gpio = 2,   /* 0x02 CAM_RESET3 */
        .is_front = 0,
        .aon_camera_id = 0xff,
        .roll_deg = 90,
        .yaw_deg = 180,
        .mclk_hz = 19200000u,
        .i2c_base = VENICE_I2C15_BASE,
        .csiphy_base = VENICE_CAM_CSIPHY1_BASE,
        .csiphy_espi_intid = VENICE_CAM_CSIPHY1_IRQ,
        .role = "rear_tele",
    },
};

const struct venice_sensor_dt_info *venice_camss_get_sensors(uint32_t *out_count) {
    if (out_count != NULL) {
        *out_count = VENICE_SENSOR_COUNT;
    }
    return g_venice_sensors;
}

/* =========================================================================
 * CCI Timing & Framing (exact DT timing parameters at 37.5 MHz cci_clk_src)
 * ========================================================================= */
int camss_cci_get_timing(enum camss_cci_mode mode, struct camss_cci_timing *out) {
    if (out == NULL) {
        return CAMSS_ERR_INVAL;
    }
    switch (mode) {
    case CAMSS_CCI_100KHZ:
        out->clk_src_hz = 37500000u; /* 0x23c3460 */
        out->thigh = 0xc9u; out->tlow = 0xaeu;
        out->tsu_sto = 0xccu; out->tsu_sta = 0xe7u;
        out->thd_dat = 0x16u; out->thd_sta = 0xa2u;
        out->tbuf = 0xe3u; out->scl_stretch_en = 0u;
        out->trdhld = 0x06u; out->tsp = 0x03u;
        return CAMSS_OK;
    case CAMSS_CCI_400KHZ:
        out->clk_src_hz = 37500000u;
        out->thigh = 0x26u; out->tlow = 0x38u;
        out->tsu_sto = 0x28u; out->tsu_sta = 0x28u;
        out->thd_dat = 0x16u; out->thd_sta = 0x23u;
        out->tbuf = 0x3eu; out->scl_stretch_en = 0u;
        out->trdhld = 0x06u; out->tsp = 0x03u;
        return CAMSS_OK;
    case CAMSS_CCI_1MHZ:
        out->clk_src_hz = 37500000u;
        out->thigh = 0x10u; out->tlow = 0x16u;
        out->tsu_sto = 0x11u; out->tsu_sta = 0x12u;
        out->thd_dat = 0x10u; out->thd_sta = 0x0fu;
        out->tbuf = 0x18u; out->scl_stretch_en = 0u;
        out->trdhld = 0x03u; out->tsp = 0x03u;
        return CAMSS_OK;
    case CAMSS_CCI_CUSTOM:
        out->clk_src_hz = 37500000u;
        out->thigh = 0x10u; out->tlow = 0x16u;
        out->tsu_sto = 0x11u; out->tsu_sta = 0x12u;
        out->thd_dat = 0x10u; out->thd_sta = 0x0fu;
        out->tbuf = 0x18u; out->scl_stretch_en = 1u;
        out->trdhld = 0x03u; out->tsp = 0x03u;
        return CAMSS_OK;
    default:
        return CAMSS_ERR_INVAL;
    }
}

int camss_cci_init(const struct camss_io_ops *io, uint64_t cci_base,
                   uint8_t master, enum camss_cci_mode mode) {
    struct camss_cci_timing t;
    uint32_t m_off;
    int rc;

    if (!camss_io_valid(io) || master > 1u) {
        return CAMSS_ERR_INVAL;
    }
    rc = camss_cci_get_timing(mode, &t);
    if (rc != CAMSS_OK) {
        return rc;
    }

    m_off = (master == 0u) ? 0u : 0x100u;
    io->write32(io->ctx, cci_base, CCI_RESET_CMD, 0x3fu);
    camss_dsb(io);

    io->write32(io->ctx, cci_base, CCI_I2C_M0_SCL_CTL + m_off,
                ((uint32_t)t.tlow << 16) | (uint32_t)t.thigh);
    io->write32(io->ctx, cci_base, CCI_I2C_M0_SDA_CTL_0 + m_off,
                ((uint32_t)t.tsu_sta << 16) | (uint32_t)t.tsu_sto);
    io->write32(io->ctx, cci_base, CCI_I2C_M0_SDA_CTL_1 + m_off,
                ((uint32_t)t.thd_sta << 16) | (uint32_t)t.thd_dat);
    io->write32(io->ctx, cci_base, CCI_I2C_M0_SDA_CTL_2 + m_off,
                (uint32_t)t.tbuf);
    io->write32(io->ctx, cci_base, CCI_I2C_M0_MISC_CTL + m_off,
                ((uint32_t)t.scl_stretch_en << 8) |
                ((uint32_t)t.trdhld << 4) |
                (uint32_t)t.tsp);

    io->write32(io->ctx, cci_base, CCI_IRQ_CLEAR_0, 0xffffffffu);
    io->write32(io->ctx, cci_base, CCI_IRQ_GLOBAL_CLEAR_CMD, 1u);
    io->write32(io->ctx, cci_base, CCI_IRQ_MASK_0,
                CCI_IRQ_M0_RD_DONE | CCI_IRQ_M0_Q0_REPORT |
                CCI_IRQ_M1_RD_DONE | CCI_IRQ_M1_Q0_REPORT |
                CCI_IRQ_RST_DONE_ACK | CCI_IRQ_ERROR_MASK);
    camss_dsb(io);
    return CAMSS_OK;
}

static uint32_t pack_byte_stream(const uint8_t *buf, uint32_t len, uint32_t word_idx,
                                 uint32_t first_shift_bits) {
    /* Packs payload bytes sequentially starting at bit offset first_shift_bits across 32-bit words. */
    uint32_t out = 0;
    for (uint32_t i = 0; i < len; i++) {
        uint32_t bit_pos = first_shift_bits + i * 8u;
        if ((bit_pos >> 5) == word_idx) {
            out |= ((uint32_t)buf[i]) << (bit_pos & 31u);
        }
    }
    return out;
}

int camss_cci_build_frame(const struct camss_cci_xfer *xfer,
                          uint32_t *out_words, uint32_t max_words,
                          uint32_t *out_count) {
    uint8_t raw[2 + CCI_I2C_MAX_DATA_BYTES];
    uint32_t idx = 0;
    uint32_t addr_pos = 0;

    if (xfer == NULL || out_words == NULL || out_count == NULL) {
        return CAMSS_ERR_INVAL;
    }
    if (xfer->master > 1u || xfer->slave_7bit < 0x08u || xfer->slave_7bit > 0x77u) {
        return CAMSS_ERR_INVAL;
    }
    if (xfer->addr_len != 1u && xfer->addr_len != 2u) {
        return CAMSS_ERR_INVAL;
    }
    if (xfer->data_len == 0u || xfer->data_len > CCI_I2C_MAX_DATA_BYTES) {
        return CAMSS_ERR_RANGE;
    }
    if (max_words < 4u) {
        return CAMSS_ERR_RANGE;
    }

    /* Word 0: SET_PARAM (7-bit slave addr in bits [11:5], retries/mode fixed) */
    out_words[idx++] = CCI_CMD_SET_PARAM | (((uint32_t)xfer->slave_7bit & 0x7fu) << 4);

    if (xfer->addr_len == 2u) {
        raw[addr_pos++] = (uint8_t)((xfer->reg_addr >> 8) & 0xffu);
    }
    raw[addr_pos++] = (uint8_t)(xfer->reg_addr & 0xffu);

    if (xfer->is_read) {
        /* Write register address (no STOP), then READ command, then REPORT */
        uint32_t w_header = CCI_CMD_I2C_WRITE | ((addr_pos & 0x0fu) << 4);
        w_header |= pack_byte_stream(raw, addr_pos, 0, 8u);
        out_words[idx++] = w_header;

        if (idx + 2u > max_words) {
            return CAMSS_ERR_RANGE;
        }
        /* READ: opcode | (byte_count << 4) | (STOP bit 12) */
        out_words[idx++] = CCI_CMD_I2C_READ | (((uint32_t)xfer->data_len & 0xffu) << 4) | (1u << 12);
        out_words[idx++] = CCI_CMD_REPORT | (1u << 4);
    } else {
        uint32_t total_bytes = addr_pos + (uint32_t)xfer->data_len;
        for (uint32_t i = 0; i < (uint32_t)xfer->data_len; i++) {
            raw[addr_pos + i] = xfer->data[i];
        }
        uint32_t total_bits = 8u + total_bytes * 8u;
        uint32_t write_words = (total_bits + 31u) / 32u;
        if (idx + write_words + 1u > max_words) {
            return CAMSS_ERR_RANGE;
        }
        for (uint32_t w = 0; w < write_words; w++) {
            uint32_t word = pack_byte_stream(raw, total_bytes, w, 8u);
            if (w == 0u) {
                word |= CCI_CMD_I2C_WRITE | ((total_bytes & 0x0fu) << 4);
            }
            out_words[idx++] = word;
        }
        out_words[idx++] = CCI_CMD_REPORT | (1u << 4);
    }

    *out_count = idx;
    return CAMSS_OK;
}

int camss_cci_exec(const struct camss_io_ops *io, uint64_t cci_base,
                   struct camss_cci_xfer *xfer, uint32_t timeout_polls) {
    uint32_t words[CCI_CMD_MAX_WORDS];
    uint32_t count = 0;
    uint32_t q_load, q_exec, rd_data, rd_lvl;
    uint32_t done_mask, nack_mask;
    uint32_t i;
    int rc;

    if (!camss_io_valid(io) || xfer == NULL || timeout_polls == 0u) {
        return CAMSS_ERR_INVAL;
    }
    rc = camss_cci_build_frame(xfer, words, CCI_CMD_MAX_WORDS, &count);
    if (rc != CAMSS_OK) {
        return rc;
    }

    if (xfer->master == 0u) {
        q_load = CCI_I2C_M0_Q0_LOAD_DATA;
        q_exec = CCI_I2C_M0_Q0_EXEC_WORD_CNT;
        rd_data = CCI_I2C_M0_READ_DATA;
        rd_lvl = CCI_I2C_M0_READ_BUF_LEVEL;
        done_mask = xfer->is_read ? CCI_IRQ_M0_RD_DONE : CCI_IRQ_M0_Q0_REPORT;
        nack_mask = CCI_IRQ_M0_Q0_NACK_ERR;
    } else {
        q_load = CCI_I2C_M1_Q0_LOAD_DATA;
        q_exec = CCI_I2C_M1_Q0_EXEC_WORD_CNT;
        rd_data = CCI_I2C_M1_READ_DATA;
        rd_lvl = CCI_I2C_M1_READ_BUF_LEVEL;
        done_mask = xfer->is_read ? CCI_IRQ_M1_RD_DONE : CCI_IRQ_M1_Q0_REPORT;
        nack_mask = CCI_IRQ_M1_Q0_NACK_ERR;
    }

    io->write32(io->ctx, cci_base, CCI_IRQ_CLEAR_0, 0xffffffffu);
    io->write32(io->ctx, cci_base, CCI_IRQ_GLOBAL_CLEAR_CMD, 1u);

    for (i = 0; i < count; i++) {
        io->write32(io->ctx, cci_base, q_load, words[i]);
    }
    io->write32(io->ctx, cci_base, q_exec, count);
    camss_dsb(io);
    io->write32(io->ctx, cci_base, CCI_QUEUE_START,
                (xfer->master == 0u) ? (1u << 0) : (1u << 2));

    uint32_t st = 0;
    uint32_t got_done = 0;
    for (i = 0; i < timeout_polls; i++) {
        st = io->read32(io->ctx, cci_base, CCI_IRQ_STATUS_0);
        if ((st & nack_mask) != 0u) {
            io->write32(io->ctx, cci_base, CCI_HALT_REQ, (xfer->master == 0u) ? 1u : 4u);
            io->write32(io->ctx, cci_base, CCI_IRQ_CLEAR_0, st);
            io->write32(io->ctx, cci_base, CCI_IRQ_GLOBAL_CLEAR_CMD, 1u);
            return CAMSS_ERR_NACK;
        }
        if ((st & done_mask) != 0u) {
            got_done = 1u;
            break;
        }
        camss_udelay(io, 10u);
    }
    if (!got_done) {
        io->write32(io->ctx, cci_base, CCI_HALT_REQ, (xfer->master == 0u) ? 1u : 4u);
        return CAMSS_ERR_TIMEOUT;
    }

    if (xfer->is_read) {
        uint32_t avail = io->read32(io->ctx, cci_base, rd_lvl);
        if (avail < (uint32_t)xfer->data_len) {
            io->write32(io->ctx, cci_base, CCI_IRQ_CLEAR_0, st);
            io->write32(io->ctx, cci_base, CCI_IRQ_GLOBAL_CLEAR_CMD, 1u);
            return CAMSS_ERR_IO;
        }
        for (i = 0; i < (uint32_t)xfer->data_len; i++) {
            xfer->data[i] = (uint8_t)(io->read32(io->ctx, cci_base, rd_data) & 0xffu);
        }
    }

    io->write32(io->ctx, cci_base, CCI_IRQ_CLEAR_0, st);
    io->write32(io->ctx, cci_base, CCI_IRQ_GLOBAL_CLEAR_CMD, 1u);
    return CAMSS_OK;
}

/* =========================================================================
 * CSIPHY v2.5.0 Lane & Timing Setup
 * ========================================================================= */
uint32_t camss_csiphy_calc_settle_cnt(enum camss_phy_mode mode,
                                      uint32_t link_freq_mhz,
                                      uint32_t timer_clk_mhz) {
    /*
     * Pure integer MIPI T_HS-SETTLE midpoint calculation:
     *   D-PHY: T_hs_settle = (85ns + 6*UI + 145ns + 10*UI) / 2 = 115ns + 8*UI
     *          UI(ns) = 1000 / link_freq_mhz  => settle_ns = 115 + 8000 / link_freq_mhz
     *          settle_cnt = (settle_ns * timer_clk_mhz) / 1000
     *   C-PHY: midpoint ~ 140ns + 7*UI (symbol rate)
     */
    if (link_freq_mhz == 0u || timer_clk_mhz == 0u) {
        return 0u;
    }
    uint32_t settle_ns = (mode == CAMSS_PHY_DPHY)
        ? (115u + (8000u / link_freq_mhz))
        : (140u + (7000u / link_freq_mhz));
    uint32_t cnt = (settle_ns * timer_clk_mhz + 500u) / 1000u;
    if (cnt < 8u) {
        cnt = 8u;
    }
    if (cnt > 0x7fu) {
        cnt = 0x7fu;
    }
    return cnt;
}

int camss_csiphy_start(const struct camss_io_ops *io, uint64_t phy_base,
                       const struct camss_csiphy_cfg *cfg) {
    if (!camss_io_valid(io) || cfg == NULL) {
        return CAMSS_ERR_INVAL;
    }
    if (cfg->mode == CAMSS_PHY_DPHY) {
        if (cfg->num_data_lanes < 1u || cfg->num_data_lanes > 4u) {
            return CAMSS_ERR_INVAL;
        }
    } else if (cfg->mode == CAMSS_PHY_CPHY) {
        if (cfg->num_data_lanes < 1u || cfg->num_data_lanes > 3u) {
            return CAMSS_ERR_INVAL;
        }
    } else {
        return CAMSS_ERR_INVAL;
    }
    if (cfg->link_freq_mhz == 0u || cfg->timer_clk_mhz == 0u) {
        return CAMSS_ERR_INVAL;
    }

    uint32_t settle_cnt = camss_csiphy_calc_settle_cnt(
        cfg->mode, cfg->link_freq_mhz, cfg->timer_clk_mhz);

    /* Assert then deassert CSIPHY v2.5.0 common SW reset (0x1000/0x1004) */
    io->write32(io->ctx, phy_base, CSIPHY_CMN_GLBL_RESET, 0x01u);
    io->write32(io->ctx, phy_base, CSIPHY_CMN_CTRL_REG, 0x01u);
    camss_dsb(io);
    camss_udelay(io, 10u);
    io->write32(io->ctx, phy_base, CSIPHY_CMN_GLBL_RESET, 0x00u);
    io->write32(io->ctx, phy_base, CSIPHY_CMN_CTRL_REG, 0x00u);
    camss_dsb(io);

    /* Mode, lane assignment (0x1084/0x108c), & v2.5.0 common CTRL7 (0x101c = 0x7a) */
    io->write32(io->ctx, phy_base, CSIPHY_CMN_PHY_MODE, (uint32_t)cfg->mode);
    io->write32(io->ctx, phy_base, CSIPHY_CMN_LANE_ASSIGN, (uint32_t)cfg->lane_assign);
    io->write32(io->ctx, phy_base, CSIPHY_CMN_COMMON_CFG, 0x7au);

    uint32_t lane_mask = 0u;
    for (uint32_t l = 0; l < cfg->num_data_lanes; l++) {
        uint32_t off = l * CSIPHY_LANE_STRIDE;
        io->write32(io->ctx, phy_base, off + CSIPHY_LN_CFG1, (cfg->mode == CAMSS_PHY_CPHY) ? 0x11u : 0x01u);
        io->write32(io->ctx, phy_base, off + CSIPHY_LN_CFG3, settle_cnt);
        io->write32(io->ctx, phy_base, off + CSIPHY_LN_TIMING_CTRL_0, 0x08u);
        io->write32(io->ctx, phy_base, off + CSIPHY_LN_TIMING_CTRL_1, settle_cnt);
        lane_mask |= (1u << l);
    }
    if (cfg->mode == CAMSS_PHY_DPHY) {
        /* Lane 4 is the dedicated clock lane on CSIPHY v2.5.0 */
        uint32_t clk_off = 4u * CSIPHY_LANE_STRIDE;
        io->write32(io->ctx, phy_base, clk_off + CSIPHY_LN_CFG1, 0x03u);
        io->write32(io->ctx, phy_base, clk_off + CSIPHY_LN_CFG3, settle_cnt);
        lane_mask |= (1u << 4);
    }

    for (uint32_t k = 0u; k < 4u; k++) {
        io->write32(io->ctx, phy_base, CSIPHY_CMN_IRQ_CLEAR0 + k * 4u, 0xffffffffu);
    }
    io->write32(io->ctx, phy_base, CSIPHY_CMN_IRQ_CMD, 1u);
    io->write32(io->ctx, phy_base, CSIPHY_CMN_LANE_ENABLE, lane_mask);
    io->write32(io->ctx, phy_base, CSIPHY_CMN_GLBL_PWR_CFG, 0x01u);
    io->write32(io->ctx, phy_base, CSIPHY_CMN_CTRL_REG, 0x01u);
    camss_dsb(io);
    return CAMSS_OK;
}

int camss_csiphy_stop(const struct camss_io_ops *io, uint64_t phy_base) {
    if (!camss_io_valid(io)) {
        return CAMSS_ERR_INVAL;
    }
    io->write32(io->ctx, phy_base, CSIPHY_CMN_CTRL_REG, 0x00u);
    io->write32(io->ctx, phy_base, CSIPHY_CMN_LANE_ENABLE, 0x00u);
    io->write32(io->ctx, phy_base, CSIPHY_CMN_GLBL_PWR_CFG, 0x00u);
    for (uint32_t k = 0u; k < 4u; k++) {
        io->write32(io->ctx, phy_base, CSIPHY_CMN_IRQ_MASK0 + k * 4u, 0x00u);
        io->write32(io->ctx, phy_base, CSIPHY_CMN_IRQ_CLEAR0 + k * 4u, 0xffffffffu);
    }
    io->write32(io->ctx, phy_base, CSIPHY_CMN_IRQ_CMD, 1u);
    io->write32(io->ctx, phy_base, CSIPHY_CMN_GLBL_RESET, 0x01u);
    camss_dsb(io);
    return CAMSS_OK;
}

/* =========================================================================
 * CSID1190 / CSID-Lite1080 RDI Path Routing
 * ========================================================================= */
int camss_csid_reset(const struct camss_io_ops *io, uint64_t csid_base,
                     uint32_t timeout_polls) {
    if (!camss_io_valid(io) || timeout_polls == 0u) {
        return CAMSS_ERR_INVAL;
    }
    io->write32(io->ctx, csid_base, CSID_TOP_IRQ_MASK, CSID_IRQ_RST_DONE);
    io->write32(io->ctx, csid_base, CSID_RST_CFG, 0x01u);
    io->write32(io->ctx, csid_base, CSID_RST_CMD, CSID_RST_STROBE | CSID_RST_SW_RESET);
    camss_dsb(io);
    for (uint32_t i = 0; i < timeout_polls; i++) {
        uint32_t st = io->read32(io->ctx, csid_base, CSID_RST_DONE_IRQ_STATUS);
        if ((st & CSID_IRQ_RST_DONE) != 0u) {
            io->write32(io->ctx, csid_base, CSID_TOP_IRQ_CLEAR, 0xffffffffu);
            io->write32(io->ctx, csid_base, CSID_CSI2_RX_IRQ_CLEAR, 0xffffffffu);
            io->write32(io->ctx, csid_base, CSID_IRQ_CMD, 1u);
            return CAMSS_OK;
        }
        camss_udelay(io, 10u);
    }
    return CAMSS_ERR_TIMEOUT;
}

int camss_csid_rdi_start(const struct camss_io_ops *io, uint64_t csid_base,
                         const struct camss_csid_rdi_cfg *cfg) {
    if (!camss_io_valid(io) || cfg == NULL) {
        return CAMSS_ERR_INVAL;
    }
    if (cfg->rdi_path >= CSID_RDI_MAX_PATHS || cfg->vc > 3u) {
        return CAMSS_ERR_INVAL;
    }
    if (cfg->csi_dt != MIPI_CSI2_DT_RAW8 &&
        cfg->csi_dt != MIPI_CSI2_DT_RAW10 &&
        cfg->csi_dt != MIPI_CSI2_DT_RAW12) {
        return CAMSS_ERR_INVAL;
    }
    if (cfg->enable_crop && (cfg->crop_w == 0u || cfg->crop_h == 0u)) {
        return CAMSS_ERR_INVAL;
    }

    uint32_t rbase = CSID_RDI_BASE(cfg->rdi_path);
    /* Plain-bypass decode format for RDI raw dump (no hardware ISP processing) */
    uint32_t cfg0 = ((uint32_t)cfg->vc << 22) |
                    ((uint32_t)cfg->csi_dt << 16) |
                    (cfg->enable_crop ? (1u << 1) : 0u) |
                    (1u << 0); /* path enable */
    uint32_t cfg1 = (0x0fu << 0); /* plain MIPI packed pass-through */

    io->write32(io->ctx, csid_base, rbase + CSID_RDI_CFG0, cfg0);
    io->write32(io->ctx, csid_base, rbase + CSID_RDI_CFG1, cfg1);

    if (cfg->enable_crop) {
        uint32_t crop_h = ((uint32_t)cfg->crop_x << 16) | (uint32_t)(cfg->crop_w - 1u);
        uint32_t crop_v = ((uint32_t)cfg->crop_y << 16) | (uint32_t)(cfg->crop_h - 1u);
        io->write32(io->ctx, csid_base, rbase + CSID_RDI_CROP_H, crop_h);
        io->write32(io->ctx, csid_base, rbase + CSID_RDI_CROP_V, crop_v);
    }

    io->write32(io->ctx, csid_base, rbase + CSID_RDI_FRM_DROP_PERIOD, cfg->subsample_period);
    io->write32(io->ctx, csid_base, rbase + CSID_RDI_FRM_DROP_PATTERN, cfg->subsample_pattern);

    io->write32(io->ctx, csid_base, CSID_RDI_IRQ_CLEAR_REG(cfg->rdi_path), 0xffffffffu);
    io->write32(io->ctx, csid_base, CSID_RDI_IRQ_MASK_REG(cfg->rdi_path),
                CSID_IRQ_SOF | CSID_IRQ_EOF | CSID_IRQ_OVERFLOW | CSID_IRQ_HALT_DONE);

    io->write32(io->ctx, csid_base, rbase + CSID_RDI_CTRL, CSID_RDI_CTRL_ENABLE);
    io->write32(io->ctx, csid_base, CSID_REG_UPDATE_CMD, CSID_RDI_RUP_PATH_BIT(cfg->rdi_path));
    io->write32(io->ctx, csid_base, CSID_CSI2_RX_CAPTURE_CTRL, 1u);
    io->write32(io->ctx, csid_base, CSID_IRQ_CMD, 1u);
    camss_dsb(io);
    return CAMSS_OK;
}

int camss_csid_rdi_stop(const struct camss_io_ops *io, uint64_t csid_base,
                        uint8_t rdi_path, uint32_t timeout_polls) {
    if (!camss_io_valid(io) || rdi_path >= CSID_RDI_MAX_PATHS || timeout_polls == 0u) {
        return CAMSS_ERR_INVAL;
    }
    uint32_t rbase = CSID_RDI_BASE(rdi_path);
    io->write32(io->ctx, csid_base, rbase + CSID_RDI_CTRL,
                CSID_RDI_CTRL_HALT_REQ | CSID_RDI_CTRL_HALT_AT_EOF);
    io->write32(io->ctx, csid_base, CSID_REG_UPDATE_CMD, CSID_RDI_RUP_PATH_BIT(rdi_path));
    camss_dsb(io);

    uint32_t halted = 0u;
    for (uint32_t i = 0; i < timeout_polls; i++) {
        uint32_t st = io->read32(io->ctx, csid_base, CSID_RDI_IRQ_STATUS_REG(rdi_path));
        if ((st & CSID_IRQ_HALT_DONE) != 0u) {
            halted = 1u;
            break;
        }
        camss_udelay(io, 10u);
    }

    io->write32(io->ctx, csid_base, rbase + CSID_RDI_CTRL, 0u);
    io->write32(io->ctx, csid_base, CSID_RDI_IRQ_MASK_REG(rdi_path), 0u);
    io->write32(io->ctx, csid_base, CSID_RDI_IRQ_CLEAR_REG(rdi_path), 0xffffffffu);
    io->write32(io->ctx, csid_base, CSID_IRQ_CMD, 1u);
    camss_dsb(io);
    return halted ? CAMSS_OK : CAMSS_ERR_TIMEOUT;
}

/* =========================================================================
 * VFE / IFE-Lite 1190 RDI AXI DMA Ping-Pong Ring Manager
 * ========================================================================= */
int camss_calc_raw_stride(uint32_t width, uint32_t format,
                          uint32_t align, uint32_t *out_stride) {
    uint64_t raw_bytes;
    if (out_stride == NULL || width == 0u || width > IFE_RDI_MAX_WIDTH) {
        return CAMSS_ERR_INVAL;
    }
    if (align == 0u || (align & (align - 1u)) != 0u) {
        return CAMSS_ERR_ALIGN;
    }
    if (format == CAMSS_FMT_RAW10_MIPI) {
        if ((width & 3u) != 0u) {
            return CAMSS_ERR_INVAL;
        }
        raw_bytes = ((uint64_t)width / 4ULL) * 5ULL;
    } else if (format == CAMSS_FMT_RAW12_MIPI) {
        if ((width & 1u) != 0u) {
            return CAMSS_ERR_INVAL;
        }
        raw_bytes = ((uint64_t)width / 2ULL) * 3ULL;
    } else {
        return CAMSS_ERR_INVAL;
    }
    uint64_t aligned = (raw_bytes + (uint64_t)align - 1ULL) & ~((uint64_t)align - 1ULL);
    if (aligned > 0xffffffffULL) {
        return CAMSS_ERR_OVERFLOW;
    }
    *out_stride = (uint32_t)aligned;
    return CAMSS_OK;
}

int camss_calc_frame_bytes(uint32_t width, uint32_t height, uint32_t format,
                           uint32_t align, uint32_t *out_stride,
                           uint64_t *out_bytes) {
    uint32_t stride = 0u;
    int rc;
    if (out_bytes == NULL || height == 0u || height > IFE_RDI_MAX_HEIGHT) {
        return CAMSS_ERR_INVAL;
    }
    rc = camss_calc_raw_stride(width, format, align, &stride);
    if (rc != CAMSS_OK) {
        return rc;
    }
    uint64_t total = (uint64_t)stride * (uint64_t)height;
    /* Guard against absurd sizes (> 512 MiB single raw frame) */
    if (total == 0ULL || total > (512ULL << 20)) {
        return CAMSS_ERR_OVERFLOW;
    }
    if (out_stride != NULL) {
        *out_stride = stride;
    }
    *out_bytes = total;
    return CAMSS_OK;
}

static int validate_dma_slot_bounds(uint64_t iova, uint64_t size,
                                    uint64_t frame_bytes,
                                    uint64_t iova_min, uint64_t iova_max) {
    if (size < frame_bytes || size == 0ULL) {
        return CAMSS_ERR_RANGE;
    }
    if ((iova & (VENICE_IFE_DMA_ALIGN - 1u)) != 0ULL) {
        return CAMSS_ERR_ALIGN;
    }
    if (iova < iova_min || iova >= iova_max) {
        return CAMSS_ERR_RANGE;
    }
    if (size > iova_max - iova) { /* overflow-safe end check */
        return CAMSS_ERR_OVERFLOW;
    }
    return CAMSS_OK;
}

int camss_format_wm_iova_36bit(uint64_t iova,
                               uint32_t *out_image_addr_reg,
                               uint32_t *out_addr_cfg_reg) {
    if (out_image_addr_reg == NULL || out_addr_cfg_reg == NULL) {
        return CAMSS_ERR_INVAL;
    }
    if ((iova & (VENICE_IFE_DMA_ALIGN - 1u)) != 0ULL) {
        return CAMSS_ERR_ALIGN;
    }
    if (iova < VENICE_IFE_IOVA_START || iova >= VENICE_IFE_IOVA_END) {
        return CAMSS_ERR_RANGE;
    }
    /* SM8950 cam_smmu declares expanded_memory (36-bit IOVA).
     * cam_vfe_bus_ver3_update_wm programs IMAGE_ADDR (0x04) = iova >> 8
     * and ADDR_CFG (0x70, image_addr_fifo_offset) = iova & 0xff. */
    *out_image_addr_reg = (uint32_t)(iova >> 8);
    *out_addr_cfg_reg   = (uint32_t)(iova & 0xffULL);
    return CAMSS_OK;
}

static void program_wm_slot_addr(const struct camss_io_ops *io, uint64_t ife_base,
                                 uint32_t wm_idx, uint64_t iova) {
    uint32_t base = IFE_BUS_WR_WM_BASE(wm_idx);
    uint32_t img_addr = (uint32_t)(iova >> 8);
    uint32_t addr_cfg = (uint32_t)(iova & 0xffULL);
    /* Write low-8-bit offset before pushing 36-bit >> 8 address into WM shadow FIFO */
    io->write32(io->ctx, ife_base, base + IFE_WM_ADDR_CFG, addr_cfg);
    io->write32(io->ctx, ife_base, base + IFE_WM_IMAGE_ADDR, img_addr);
}

int camss_rdi_ring_init(struct camss_rdi_ring *ring,
                        uint64_t ife_base, uint32_t wm_index,
                        uint64_t iova_min, uint64_t iova_max,
                        uint32_t width, uint32_t height, uint32_t format,
                        const uint64_t *slot_iovas, const uint64_t *slot_sizes,
                        uint32_t slot_count) {
    uint32_t stride = 0u;
    uint64_t frame_bytes = 0ULL;
    int rc;

    if (ring == NULL || slot_iovas == NULL || slot_sizes == NULL) {
        return CAMSS_ERR_INVAL;
    }
    if (wm_index >= IFE_RDI_MAX_WMS) {
        return CAMSS_ERR_INVAL;
    }
    if (slot_count < CAMSS_RING_MIN_SLOTS || slot_count > CAMSS_RING_MAX_SLOTS) {
        return CAMSS_ERR_INVAL;
    }
    if (iova_min < VENICE_IFE_IOVA_START || iova_max > VENICE_IFE_IOVA_END || iova_min >= iova_max) {
        return CAMSS_ERR_RANGE;
    }

    rc = camss_calc_frame_bytes(width, height, format, VENICE_IFE_DMA_ALIGN,
                                &stride, &frame_bytes);
    if (rc != CAMSS_OK) {
        return rc;
    }

    for (uint32_t i = 0; i < slot_count; i++) {
        rc = validate_dma_slot_bounds(slot_iovas[i], slot_sizes[i], frame_bytes,
                                      iova_min, iova_max);
        if (rc != CAMSS_OK) {
            return rc;
        }
        /* Reject overlapping DMA buffers */
        for (uint32_t j = 0; j < i; j++) {
            uint64_t a0 = slot_iovas[i];
            uint64_t a1 = a0 + slot_sizes[i];
            uint64_t b0 = slot_iovas[j];
            uint64_t b1 = b0 + slot_sizes[j];
            if (a0 < b1 && b0 < a1) {
                return CAMSS_ERR_RANGE;
            }
        }
    }

    camss_memzero(ring, sizeof(*ring));
    ring->ife_base = ife_base;
    ring->wm_index = wm_index;
    ring->iova_min = iova_min;
    ring->iova_max = iova_max;
    ring->width = width;
    ring->height = height;
    ring->stride = stride;
    ring->format = format;
    ring->frame_bytes = frame_bytes;
    ring->slot_count = slot_count;
    ring->next_seq = 1ULL;
    ring->consumer_idx = CAMSS_RING_MAX_SLOTS; /* none */

    for (uint32_t i = 0; i < slot_count; i++) {
        ring->slots[i].iova = slot_iovas[i];
        ring->slots[i].size_bytes = slot_sizes[i];
        ring->slots[i].state = CAMSS_SLOT_FREE;
    }

    ring->ping_idx = 0u;
    ring->pong_idx = 1u;
    ring->slots[0].state = CAMSS_SLOT_HW_PING;
    ring->slots[1].state = CAMSS_SLOT_HW_PONG;
    ring->next_alloc_idx = (slot_count > 2u) ? 2u : 0u;
    ring->active_bank = 0u;
    ring->state = CAMSS_PIPE_CONFIGURED;
    return CAMSS_OK;
}

int camss_rdi_ring_start(const struct camss_io_ops *io, struct camss_rdi_ring *ring) {
    if (!camss_io_valid(io) || ring == NULL) {
        return CAMSS_ERR_INVAL;
    }
    if (ring->state != CAMSS_PIPE_CONFIGURED) {
        return CAMSS_ERR_STATE;
    }
    uint32_t wm_base = IFE_BUS_WR_WM_BASE(ring->wm_index);

    /* Configure cam_vfe_bus_ver3 WM geometry before pushing 2 shadow-FIFO addresses */
    io->write32(io->ctx, ring->ife_base, wm_base + IFE_WM_IMAGE_CFG_0,
                ((ring->height & 0xffffu) << 16) | (ring->stride & 0xffffu));
    io->write32(io->ctx, ring->ife_base, wm_base + IFE_WM_IMAGE_CFG_1, 0u);
    io->write32(io->ctx, ring->ife_base, wm_base + IFE_WM_STRIDE, ring->stride);
    io->write32(io->ctx, ring->ife_base, wm_base + IFE_WM_FRAME_INCR, (uint32_t)ring->frame_bytes);
    io->write32(io->ctx, ring->ife_base, wm_base + IFE_WM_PACKER_CFG, 0u);
    io->write32(io->ctx, ring->ife_base, wm_base + IFE_WM_CORE_CFG, 0u);

    ring->active_bank = 0u;
    program_wm_slot_addr(io, ring->ife_base, ring->wm_index,
                         ring->slots[ring->ping_idx].iova);
    program_wm_slot_addr(io, ring->ife_base, ring->wm_index,
                         ring->slots[ring->pong_idx].iova);

    io->write32(io->ctx, ring->ife_base, IFE_BUS_WR_IRQ_CLEAR0, 0xffffffffu);
    io->write32(io->ctx, ring->ife_base, IFE_BUS_WR_IRQ_MASK0,
                IFE_BUS_WR_IRQ_BUF_DONE(ring->wm_index) |
                IFE_BUS_WR_IRQ_OVERFLOW(ring->wm_index));

    io->write32(io->ctx, ring->ife_base, wm_base + IFE_WM_CFG,
                IFE_WM_CFG_EN | IFE_WM_CFG_MODE_FRAME);
    io->write32(io->ctx, ring->ife_base, IFE_RDI_REG_UPDATE_CMD, 1u);
    io->write32(io->ctx, ring->ife_base, IFE_BUS_WR_IRQ_CMD, 1u);
    io->write32(io->ctx, ring->ife_base, IFE_RDI_IRQ_CMD, 1u);
    camss_dsb(io);

    ring->state = CAMSS_PIPE_STREAMING;
    return CAMSS_OK;
}

static int find_free_slot(const struct camss_rdi_ring *ring, uint32_t *out_idx) {
    for (uint32_t k = 0; k < ring->slot_count; k++) {
        uint32_t idx = (ring->next_alloc_idx + k) % ring->slot_count;
        if (ring->slots[idx].state == CAMSS_SLOT_FREE) {
            *out_idx = idx;
            return 1;
        }
    }
    return 0;
}

int camss_rdi_ring_handle_irq(const struct camss_io_ops *io, struct camss_rdi_ring *ring,
                              uint64_t now_ts, uint32_t *out_ready_slot) {
    if (!camss_io_valid(io) || ring == NULL) {
        return CAMSS_ERR_INVAL;
    }
    if (ring->state != CAMSS_PIPE_STREAMING) {
        return CAMSS_ERR_STATE;
    }

    uint32_t st = io->read32(io->ctx, ring->ife_base, IFE_BUS_WR_IRQ_STATUS0);
    uint32_t done_bit = IFE_BUS_WR_IRQ_BUF_DONE(ring->wm_index);
    uint32_t ovf_bit  = IFE_BUS_WR_IRQ_OVERFLOW(ring->wm_index);

    if ((st & (done_bit | ovf_bit)) == 0u) {
        return CAMSS_OK;
    }

    io->write32(io->ctx, ring->ife_base, IFE_BUS_WR_IRQ_CLEAR0, st & (done_bit | ovf_bit));
    io->write32(io->ctx, ring->ife_base, IFE_BUS_WR_IRQ_CMD, 1u);
    io->write32(io->ctx, ring->ife_base, IFE_RDI_IRQ_CMD, 1u);

    if ((st & ovf_bit) != 0u) {
        ring->overflow_irqs++;
        ring->frames_dropped++;
    }
    if ((st & done_bit) == 0u) {
        return CAMSS_OK;
    }

    /* Read ADDR_FIFO_STATUS (0x68); cam_vfe_bus_ver3 drains its 2-entry active shadow
     * queue in strict FIFO order (slot 0 -> slot 1 -> slot 0 ...). */
    (void)io->read32(io->ctx, ring->ife_base,
                     IFE_BUS_WR_WM_BASE(ring->wm_index) + IFE_WM_STATUS);
    uint32_t completed_is_pong = ring->active_bank;
    ring->active_bank ^= 1u;
    uint32_t done_idx = completed_is_pong ? ring->pong_idx : ring->ping_idx;

    /* Find a FREE slot to refill the completed bank without overwriting CONSUMER/READY slots. */
    uint32_t refill_idx = 0u;
    if (find_free_slot(ring, &refill_idx)) {
        ring->slots[done_idx].state = CAMSS_SLOT_READY;
        ring->slots[done_idx].sequence = ring->next_seq++;
        ring->slots[done_idx].timestamp = now_ts;
        ring->frames_done++;

        ring->slots[refill_idx].state = completed_is_pong ? CAMSS_SLOT_HW_PONG : CAMSS_SLOT_HW_PING;
        if (completed_is_pong) {
            ring->pong_idx = refill_idx;
        } else {
            ring->ping_idx = refill_idx;
        }
        ring->next_alloc_idx = (refill_idx + 1u) % ring->slot_count;
        program_wm_slot_addr(io, ring->ife_base, ring->wm_index,
                             ring->slots[refill_idx].iova);
        io->write32(io->ctx, ring->ife_base, IFE_RDI_REG_UPDATE_CMD, 1u);
        camss_dsb(io);

        if (out_ready_slot != NULL) {
            *out_ready_slot = done_idx;
        }
    } else {
        /* All non-HW slots are busy (consumer stalled): drop frame and reuse bank safely. */
        ring->frames_dropped++;
        ring->next_seq++;
        program_wm_slot_addr(io, ring->ife_base, ring->wm_index,
                             ring->slots[done_idx].iova);
        io->write32(io->ctx, ring->ife_base, IFE_RDI_REG_UPDATE_CMD, 1u);
        camss_dsb(io);
        if (out_ready_slot != NULL) {
            *out_ready_slot = CAMSS_RING_MAX_SLOTS;
        }
    }
    return CAMSS_OK;
}

int camss_rdi_ring_acquire(struct camss_rdi_ring *ring, uint32_t *out_slot_idx) {
    if (ring == NULL || out_slot_idx == NULL) {
        return CAMSS_ERR_INVAL;
    }
    /* Return newest READY frame (lowest latency for QR scan & viewfinder) */
    uint32_t best_idx = CAMSS_RING_MAX_SLOTS;
    uint64_t best_seq = 0ULL;
    for (uint32_t i = 0; i < ring->slot_count; i++) {
        if (ring->slots[i].state == CAMSS_SLOT_READY) {
            if (best_idx == CAMSS_RING_MAX_SLOTS || ring->slots[i].sequence > best_seq) {
                best_idx = i;
                best_seq = ring->slots[i].sequence;
            }
        }
    }
    if (best_idx == CAMSS_RING_MAX_SLOTS) {
        return CAMSS_ERR_BUSY;
    }
    /* Recycle any older READY frames so consumer never starves DMA ring */
    for (uint32_t i = 0; i < ring->slot_count; i++) {
        if (i != best_idx && ring->slots[i].state == CAMSS_SLOT_READY) {
            ring->slots[i].state = CAMSS_SLOT_FREE;
            ring->frames_dropped++;
        }
    }
    ring->slots[best_idx].state = CAMSS_SLOT_CONSUMER;
    ring->consumer_idx = best_idx;
    *out_slot_idx = best_idx;
    return CAMSS_OK;
}

int camss_rdi_ring_release(struct camss_rdi_ring *ring, uint32_t slot_idx) {
    if (ring == NULL || slot_idx >= ring->slot_count) {
        return CAMSS_ERR_INVAL;
    }
    if (ring->slots[slot_idx].state != CAMSS_SLOT_CONSUMER) {
        return CAMSS_ERR_STATE;
    }
    ring->slots[slot_idx].state = CAMSS_SLOT_FREE;
    if (ring->consumer_idx == slot_idx) {
        ring->consumer_idx = CAMSS_RING_MAX_SLOTS;
    }
    return CAMSS_OK;
}

int camss_rdi_ring_quiesce(const struct camss_io_ops *io, struct camss_rdi_ring *ring,
                           uint32_t timeout_polls) {
    if (!camss_io_valid(io) || ring == NULL || timeout_polls == 0u) {
        return CAMSS_ERR_INVAL;
    }
    if (ring->state == CAMSS_PIPE_IDLE) {
        return CAMSS_OK;
    }
    ring->state = CAMSS_PIPE_QUIESCING;
    uint32_t wm_base = IFE_BUS_WR_WM_BASE(ring->wm_index);

    /* Disable write-master, mask & clear IRQs, wait for DMA idle */
    io->write32(io->ctx, ring->ife_base, wm_base + IFE_WM_CFG, 0u);
    io->write32(io->ctx, ring->ife_base, IFE_RDI_REG_UPDATE_CMD, 1u);
    io->write32(io->ctx, ring->ife_base, IFE_BUS_WR_IRQ_MASK0, 0u);
    io->write32(io->ctx, ring->ife_base, IFE_BUS_WR_IRQ_CLEAR0, 0xffffffffu);
    io->write32(io->ctx, ring->ife_base, IFE_RDI_IRQ_CMD, 1u);
    camss_dsb(io);

    uint32_t idle = 0u;
    for (uint32_t i = 0; i < timeout_polls; i++) {
        uint32_t st = io->read32(io->ctx, ring->ife_base, wm_base + IFE_WM_STATUS);
        if ((st & IFE_WM_STATUS_IDLE) != 0u) {
            idle = 1u;
            break;
        }
        camss_udelay(io, 10u);
    }

    if (!idle) {
        /* Force global reset on stuck AXI write master so DDR is never corrupted post-stop */
        io->write32(io->ctx, ring->ife_base, IFE_RDI_GLOBAL_RESET_CMD, 1u);
        camss_dsb(io);
        ring->state = CAMSS_PIPE_FAULT;
        return CAMSS_ERR_TIMEOUT;
    }

    /* Reset ping/pong slots cleanly for safe restart */
    for (uint32_t i = 0; i < ring->slot_count; i++) {
        ring->slots[i].state = CAMSS_SLOT_FREE;
    }
    ring->ping_idx = 0u;
    ring->pong_idx = 1u;
    ring->slots[0].state = CAMSS_SLOT_HW_PING;
    ring->slots[1].state = CAMSS_SLOT_HW_PONG;
    ring->next_alloc_idx = (ring->slot_count > 2u) ? 2u : 0u;
    ring->consumer_idx = CAMSS_RING_MAX_SLOTS;
    ring->active_bank = 0u;
    ring->state = CAMSS_PIPE_IDLE;
    return CAMSS_OK;
}

int camss_pipeline_quiesce(const struct camss_io_ops *io,
                           struct camss_rdi_ring *ring,
                           uint64_t csid_base, uint8_t rdi_path,
                           uint64_t phy_base, uint32_t timeout_polls) {
    int rc_ife, rc_csid, rc_phy;
    if (!camss_io_valid(io) || ring == NULL) {
        return CAMSS_ERR_INVAL;
    }
    /* Strict reverse shutdown order: stop AXI DMA -> halt CSID -> power down CSIPHY */
    rc_ife  = camss_rdi_ring_quiesce(io, ring, timeout_polls);
    rc_csid = camss_csid_rdi_stop(io, csid_base, rdi_path, timeout_polls);
    rc_phy  = camss_csiphy_stop(io, phy_base);
    if (rc_ife != CAMSS_OK) {
        return rc_ife;
    }
    if (rc_csid != CAMSS_OK) {
        return rc_csid;
    }
    return rc_phy;
}

int camss_fill_rwframe_hdr(struct camss_rwframe_hdr *hdr,
                           const struct camss_rdi_ring *ring,
                           uint32_t slot_idx, uint8_t sensor_idx,
                           uint8_t bayer_order, uint32_t black_level,
                           const char *chip_name) {
    if (hdr == NULL || ring == NULL || slot_idx >= ring->slot_count) {
        return CAMSS_ERR_INVAL;
    }
    if (bayer_order > CAMSS_BAYER_BGGR) {
        return CAMSS_ERR_INVAL;
    }
    camss_memzero(hdr, sizeof(*hdr));
    const char *m = CAMSS_RWFRAME_MAGIC;
    for (int i = 0; i < 8; i++) {
        hdr->magic[i] = m[i];
    }
    hdr->header_bytes = (uint32_t)sizeof(*hdr);
    hdr->width = ring->width;
    hdr->height = ring->height;
    hdr->stride = ring->stride;
    hdr->format = ring->format;
    hdr->bayer = (uint32_t)bayer_order;
    hdr->black = black_level;
    hdr->sequence = ring->slots[slot_idx].sequence;
    hdr->time = ring->slots[slot_idx].timestamp;
    hdr->sensor = (uint32_t)sensor_idx;
    hdr->focus = CAMSS_NO_FOCUS;
    hdr->upside_down = (sensor_idx == 1u) ? 1u : 0u; /* front roll=270 */
    hdr->darwin_back = 0u;  /* sensor0: rear_wide */
    hdr->darwin_front = 1u; /* sensor1: front */
    camss_copy_cstr(hdr->chip, sizeof(hdr->chip), chip_name);
    return CAMSS_OK;
}

/* =========================================================================
 * v3: OTA-Verified Sensor Chip-ID Probe Table + RAW10 -> NV12 Preview Bridge
 * ========================================================================= */
static const struct camss_sensor_id_spec g_venice_sensor_ids[VENICE_SENSOR_COUNT] = {
    {
        .cell_index = 0u,
        .i2c_addr_7bit = 0x10u,
        .csiphy_index = 3u,
        .requires_pmh0110_i3c_mux = 1u,
        .chip_id_reg = 0x3107u,
        .expected_chip_id = 0xbf89u,
        .csiphy_espi_intid = VENICE_CAM_CSIPHY3_IRQ,
        .i2c_base = VENICE_I2C14_BASE,
        .candidates = "wide_a|wide_b",
    },
    {
        .cell_index = 1u,
        .i2c_addr_7bit = 0x10u,
        .csiphy_index = 4u,
        .requires_pmh0110_i3c_mux = 0u,
        .chip_id_reg = 0x300bu,
        .expected_chip_id = 0x5144u,
        .csiphy_espi_intid = VENICE_CAM_CSIPHY4_IRQ,
        .i2c_base = VENICE_I2C9_BASE,
        .candidates = "front_a",
    },
    {
        .cell_index = 2u,
        .i2c_addr_7bit = 0x36u,
        .csiphy_index = 2u,
        .requires_pmh0110_i3c_mux = 0u,
        .chip_id_reg = 0x300bu,
        .expected_chip_id = 0x504du,
        .csiphy_espi_intid = VENICE_CAM_CSIPHY2_IRQ,
        .i2c_base = VENICE_I2C8_BASE,
        .candidates = "ultra_a",
    },
    {
        .cell_index = 3u,
        .i2c_addr_7bit = 0x2du,
        .csiphy_index = 1u,
        .requires_pmh0110_i3c_mux = 0u,
        .chip_id_reg = 0x0000u,
        .expected_chip_id = 0x1b75u,
        .csiphy_espi_intid = VENICE_CAM_CSIPHY1_IRQ,
        .i2c_base = VENICE_I2C15_BASE,
        .candidates = "tele_a|tele_b",
    },
};

const struct camss_sensor_id_spec *camss_get_sensor_id_specs(uint32_t *out_count) {
    if (out_count != NULL) {
        *out_count = VENICE_SENSOR_COUNT;
    }
    return g_venice_sensor_ids;
}

int camss_lookup_sensor_by_id(uint64_t i2c_base, uint8_t addr_7bit, uint16_t chip_id,
                              const struct camss_sensor_id_spec **out_spec) {
    if (out_spec == NULL) {
        return CAMSS_ERR_INVAL;
    }
    *out_spec = NULL;
    for (uint32_t i = 0u; i < VENICE_SENSOR_COUNT; i++) {
        if (g_venice_sensor_ids[i].i2c_base == i2c_base &&
            g_venice_sensor_ids[i].i2c_addr_7bit == addr_7bit &&
            g_venice_sensor_ids[i].expected_chip_id == chip_id) {
            *out_spec = &g_venice_sensor_ids[i];
            return CAMSS_OK;
        }
    }
    return CAMSS_ERR_INVAL;
}

static uint32_t align_up_u32(uint32_t v, uint32_t align) {
    return (v + (align - 1u)) & ~(align - 1u);
}

int camss_build_preview_surface_desc(uint32_t width, uint32_t height, uint8_t sensor_idx,
                                     struct camss_preview_surface_desc *out) {
    uint32_t y_stride, uv_stride;
    uint64_t y_bytes, uv_bytes, total;

    if (out == NULL || sensor_idx >= VENICE_SENSOR_COUNT) {
        return CAMSS_ERR_INVAL;
    }
    if (width == 0u || height == 0u || (width & 1u) != 0u || (height & 1u) != 0u) {
        return CAMSS_ERR_ALIGN;
    }
    if (width > IFE_RDI_MAX_WIDTH || height > IFE_RDI_MAX_HEIGHT) {
        return CAMSS_ERR_RANGE;
    }
    y_stride = align_up_u32(width, CAMSS_PREVIEW_NV12_ALIGN);
    uv_stride = y_stride;
    y_bytes = (uint64_t)y_stride * (uint64_t)height;
    uv_bytes = (uint64_t)uv_stride * (uint64_t)(height >> 1);
    total = y_bytes + uv_bytes;
    if (total > 0xffffffffULL) {
        return CAMSS_ERR_OVERFLOW;
    }
    camss_memzero(out, sizeof(*out));
    out->pixel_format = CAMSS_PREVIEW_FOURCC_420V;
    out->width = width;
    out->height = height;
    out->y_stride = y_stride;
    out->y_offset = 0u;
    out->y_bytes = (uint32_t)y_bytes;
    out->uv_stride = uv_stride;
    out->uv_offset = (uint32_t)y_bytes;
    out->uv_bytes = (uint32_t)uv_bytes;
    out->total_bytes = (uint32_t)total;
    out->ycbcr_matrix = CAMSS_PREVIEW_MATRIX_709;
    out->sensor_idx = sensor_idx;
    return CAMSS_OK;
}

int camss_build_vpu_nv12_surface_desc(uint32_t width, uint32_t height, uint8_t sensor_idx,
                                      struct camss_preview_surface_desc *out) {
    uint32_t y_stride, uv_stride, y_scan, uv_scan;
    uint64_t y_bytes, uv_bytes, total, aligned_total;

    if (out == NULL || sensor_idx >= VENICE_SENSOR_COUNT) {
        return CAMSS_ERR_INVAL;
    }
    if (width == 0u || height == 0u || (width & 1u) != 0u || (height & 1u) != 0u) {
        return CAMSS_ERR_ALIGN;
    }
    if (width < 96u || height < 96u || width > 8192u || height > 4320u) {
        return CAMSS_ERR_RANGE;
    }
    /* Match Iris4 VPU40/VPU50 linear NV12 geometry: 128B stride, independent 32-row Y & UV
     * scanline padding, and 4096B DMA allocation alignment for zero-copy cb-ns-pxl import. */
    y_stride = align_up_u32(width, CAMSS_VPU_NV12_STRIDE_ALIGN);
    uv_stride = y_stride;
    y_scan = align_up_u32(height, CAMSS_VPU_NV12_SCANLINE_ALIGN);
    uv_scan = align_up_u32((height + 1u) >> 1, CAMSS_VPU_NV12_SCANLINE_ALIGN);
    y_bytes = (uint64_t)y_stride * (uint64_t)y_scan;
    uv_bytes = (uint64_t)uv_stride * (uint64_t)uv_scan;
    total = y_bytes + uv_bytes;
    aligned_total = (total + (uint64_t)CAMSS_VPU_NV12_DMA_ALIGN - 1ULL) &
                    ~((uint64_t)CAMSS_VPU_NV12_DMA_ALIGN - 1ULL);
    if (aligned_total == 0ULL || aligned_total > 0xffffffffULL) {
        return CAMSS_ERR_OVERFLOW;
    }
    camss_memzero(out, sizeof(*out));
    out->pixel_format = CAMSS_PREVIEW_FOURCC_420V;
    out->width = width;
    out->height = height;
    out->y_stride = y_stride;
    out->y_offset = 0u;
    out->y_bytes = (uint32_t)y_bytes;
    out->uv_stride = uv_stride;
    out->uv_offset = (uint32_t)y_bytes;
    out->uv_bytes = (uint32_t)uv_bytes;
    out->total_bytes = (uint32_t)aligned_total;
    out->ycbcr_matrix = CAMSS_PREVIEW_MATRIX_709;
    out->sensor_idx = sensor_idx;
    return CAMSS_OK;
}

static uint32_t unpack_raw10_px(const uint8_t *row, uint32_t x) {
    /* MIPI CSI-2 RAW10: 4 pixels packed into 5 bytes (MSBs in [0..3], LSB pairs in [4]). */
    uint32_t grp = (x >> 2) * 5u;
    uint32_t lane = x & 3u;
    uint32_t msb = (uint32_t)row[grp + lane];
    uint32_t lsb = ((uint32_t)row[grp + 4u] >> (lane * 2u)) & 3u;
    return (msb << 2) | lsb; /* 0..1023 */
}

int camss_raw10_to_nv12_preview(const uint8_t *raw10, uint32_t raw_stride,
                                uint32_t width, uint32_t height, uint8_t bayer_order,
                                const struct camss_preview_surface_desc *surf,
                                uint8_t *nv12_out, uint32_t nv12_cap) {
    uint32_t min_row_bytes;

    if (raw10 == NULL || surf == NULL || nv12_out == NULL) {
        return CAMSS_ERR_INVAL;
    }
    if (bayer_order > CAMSS_BAYER_BGGR) {
        return CAMSS_ERR_INVAL;
    }
    if (width == 0u || height == 0u || (width & 3u) != 0u || (height & 1u) != 0u) {
        return CAMSS_ERR_ALIGN;
    }
    if (width > IFE_RDI_MAX_WIDTH || height > IFE_RDI_MAX_HEIGHT) {
        return CAMSS_ERR_RANGE;
    }
    if (surf->width != width || surf->height != height) {
        return CAMSS_ERR_RANGE;
    }
    if (surf->y_stride < width || surf->uv_stride < width) {
        return CAMSS_ERR_RANGE;
    }
    uint64_t y_bytes = (uint64_t)surf->y_stride * (uint64_t)height;
    uint64_t uv_bytes = (uint64_t)surf->uv_stride * (uint64_t)(height >> 1);
    uint64_t y_end = (uint64_t)surf->y_offset + y_bytes;
    uint64_t uv_end = (uint64_t)surf->uv_offset + uv_bytes;
    if (y_end < (uint64_t)surf->y_offset || uv_end < (uint64_t)surf->uv_offset) {
        return CAMSS_ERR_OVERFLOW;
    }
    if (nv12_cap < surf->total_bytes || y_end > nv12_cap || uv_end > nv12_cap) {
        return CAMSS_ERR_RANGE;
    }
    /* Reject overlapping Y and UV planes */
    if ((uint64_t)surf->uv_offset < y_end && (uint64_t)surf->y_offset < uv_end) {
        return CAMSS_ERR_RANGE;
    }
    min_row_bytes = (width >> 2) * 5u;
    if (raw_stride < min_row_bytes) {
        return CAMSS_ERR_RANGE;
    }

    uint8_t *y_plane = nv12_out + surf->y_offset;
    uint8_t *uv_plane = nv12_out + surf->uv_offset;

    for (uint32_t y = 0u; y < height; y += 2u) {
        const uint8_t *r0 = raw10 + (size_t)y * (size_t)raw_stride;
        const uint8_t *r1 = raw10 + (size_t)(y + 1u) * (size_t)raw_stride;
        uint8_t *y0 = y_plane + (size_t)y * (size_t)surf->y_stride;
        uint8_t *y1 = y_plane + (size_t)(y + 1u) * (size_t)surf->y_stride;
        uint8_t *uv = uv_plane + (size_t)(y >> 1) * (size_t)surf->uv_stride;

        for (uint32_t x = 0u; x < width; x += 2u) {
            uint32_t p00 = unpack_raw10_px(r0, x);
            uint32_t p01 = unpack_raw10_px(r0, x + 1u);
            uint32_t p10 = unpack_raw10_px(r1, x);
            uint32_t p11 = unpack_raw10_px(r1, x + 1u);
            uint32_t r, g, b;

            switch (bayer_order) {
            case CAMSS_BAYER_RGGB: r = p00; g = (p01 + p10) >> 1; b = p11; break;
            case CAMSS_BAYER_GRBG: g = (p00 + p11) >> 1; r = p01; b = p10; break;
            case CAMSS_BAYER_GBRG: g = (p00 + p11) >> 1; b = p01; r = p10; break;
            default:               b = p00; g = (p01 + p10) >> 1; r = p11; break;
            }

            /* 8-bit fixed-point BT.709-like conversion (shift >> 10 converts 10b -> 8b) */
            uint32_t r8 = r >> 2, g8 = g >> 2, b8 = b >> 2;
            uint32_t luma = (54u * r8 + 183u * g8 + 19u * b8) >> 8;
            int32_t cb = 128 + (((-29 * (int32_t)r8 - 99 * (int32_t)g8 + 128 * (int32_t)b8)) >> 8);
            int32_t cr = 128 + (((128 * (int32_t)r8 - 116 * (int32_t)g8 - 12 * (int32_t)b8)) >> 8);
            if (luma > 255u) luma = 255u;
            if (cb < 0) cb = 0; else if (cb > 255) cb = 255;
            if (cr < 0) cr = 0; else if (cr > 255) cr = 255;

            y0[x] = (uint8_t)luma;
            y0[x + 1u] = (uint8_t)luma;
            y1[x] = (uint8_t)luma;
            y1[x + 1u] = (uint8_t)luma;
            uv[x] = (uint8_t)cb;
            uv[x + 1u] = (uint8_t)cr;
        }
    }
    return CAMSS_OK;
}

/* =========================================================================
 * v4: Boot-arg Gated (camss_probe=) CCI Sensor-ID Probe & RDI0->NV12 Contract
 * ========================================================================= */
extern int PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_arg);

static const struct camss_sensor_probe_meta g_venice_probe_meta[VENICE_SENSOR_COUNT] = {
    {
        .cell_index = 0u,
        .i2c_bus_num = 14u,
        .i2c_addr_7bit = 0x10u,
        .i2c_addr_8bit = 0x20u,
        .addr_type = 2u,
        .data_type = 2u,
        .dt_i2c_mode = 3u,
        .csiphy_index = 3u,
        .mclk_tlmm_gpio = 90u,
        .reset_tlmm_gpio = 73u,
        .requires_pmh0110_i3c_mux = 1u,
        .is_ambiguous_ab = 1u,
        .chip_id_reg = 0x3107u,
        .expected_chip_id = 0xbf89u,
        .id_mask = 0xffffu,
        .csiphy_espi_intid = VENICE_CAM_CSIPHY3_IRQ,
        .i2c_base = VENICE_I2C14_BASE,
        .csiphy_base = VENICE_CAM_CSIPHY3_BASE,
        .candidates = "wide_a|wide_b",
    },
    {
        .cell_index = 1u,
        .i2c_bus_num = 9u,
        .i2c_addr_7bit = 0x10u,
        .i2c_addr_8bit = 0x20u,
        .addr_type = 2u,
        .data_type = 2u,
        .dt_i2c_mode = 3u,
        .csiphy_index = 4u,
        .mclk_tlmm_gpio = 93u,
        .reset_tlmm_gpio = 7u,
        .requires_pmh0110_i3c_mux = 0u,
        .is_ambiguous_ab = 0u,
        .chip_id_reg = 0x300bu,
        .expected_chip_id = 0x5144u,
        .id_mask = 0xffffu,
        .csiphy_espi_intid = VENICE_CAM_CSIPHY4_IRQ,
        .i2c_base = VENICE_I2C9_BASE,
        .csiphy_base = VENICE_CAM_CSIPHY4_BASE,
        .candidates = "front_a",
    },
    {
        .cell_index = 2u,
        .i2c_bus_num = 8u,
        .i2c_addr_7bit = 0x36u,
        .i2c_addr_8bit = 0x6cu,
        .addr_type = 2u,
        .data_type = 2u,
        .dt_i2c_mode = 3u,
        .csiphy_index = 2u,
        .mclk_tlmm_gpio = 91u,
        .reset_tlmm_gpio = 3u,
        .requires_pmh0110_i3c_mux = 0u,
        .is_ambiguous_ab = 0u,
        .chip_id_reg = 0x300bu,
        .expected_chip_id = 0x504du,
        .id_mask = 0xffffu,
        .csiphy_espi_intid = VENICE_CAM_CSIPHY2_IRQ,
        .i2c_base = VENICE_I2C8_BASE,
        .csiphy_base = VENICE_CAM_CSIPHY2_BASE,
        .candidates = "ultra_a",
    },
    {
        .cell_index = 3u,
        .i2c_bus_num = 15u,
        .i2c_addr_7bit = 0x2du,
        .i2c_addr_8bit = 0x5au,
        .addr_type = 2u,
        .data_type = 2u,
        .dt_i2c_mode = 3u,
        .csiphy_index = 1u,
        .mclk_tlmm_gpio = 92u,
        .reset_tlmm_gpio = 2u,
        .requires_pmh0110_i3c_mux = 0u,
        .is_ambiguous_ab = 1u,
        .chip_id_reg = 0x0000u,
        .expected_chip_id = 0x1b75u,
        .id_mask = 0xffffu, /* stock config lists mask=0xffffffff with 16-bit data_type=2 */
        .csiphy_espi_intid = VENICE_CAM_CSIPHY1_IRQ,
        .i2c_base = VENICE_I2C15_BASE,
        .csiphy_base = VENICE_CAM_CSIPHY1_BASE,
        .candidates = "tele_a|tele_b",
    },
};

const struct camss_sensor_probe_meta *camss_get_sensor_probe_meta(uint32_t *out_count) {
    if (out_count != NULL) {
        *out_count = VENICE_SENSOR_COUNT;
    }
    return g_venice_probe_meta;
}

int camss_is_allowed_cci_base(uint64_t cci_base) {
    return (cci_base == VENICE_CAM_CCI0_BASE || cci_base == VENICE_CAM_CCI1_BASE) ? 1 : 0;
}

int camss_cci_build_id_read_frame(uint8_t slave_7bit, uint16_t reg_addr,
                                  uint32_t *out_words, uint32_t max_words,
                                  uint32_t *out_count) {
    if (out_words == NULL || out_count == NULL) {
        return CAMSS_ERR_INVAL;
    }
    if (slave_7bit < 0x08u || slave_7bit > 0x77u) {
        return CAMSS_ERR_INVAL;
    }
    if (max_words < 4u) {
        return CAMSS_ERR_RANGE;
    }
    uint8_t reg_be[2];
    reg_be[0] = (uint8_t)((reg_addr >> 8) & 0xffu);
    reg_be[1] = (uint8_t)(reg_addr & 0xffu);

    /* Repeated-START 16-bit register read sequence (mainline i2c-qcom-cci):
     *   0: SET_PARAM (7-bit slave address)
     *   1: I2C_WRITE_DISABLE_P (2 address bytes, NO STOP)
     *   2: I2C_READ (2 bytes, STOP=1)
     *   3: REPORT (completion IRQ) */
    out_words[0] = CCI_CMD_SET_PARAM | (((uint32_t)slave_7bit & 0x7fu) << 4);
    out_words[1] = CCI_CMD_I2C_WRITE_DISABLE_P | (2u << 4) | pack_byte_stream(reg_be, 2u, 0u, 8u);
    out_words[2] = CCI_CMD_I2C_READ | (2u << 4) | (1u << 12);
    out_words[3] = CCI_CMD_REPORT | (1u << 4);
    *out_count = 4u;
    return CAMSS_OK;
}

int camss_cci_read_chip_id(const struct camss_io_ops *io, uint64_t cci_base,
                           uint8_t master, uint8_t slave_7bit,
                           uint16_t reg_addr, uint32_t timeout_polls,
                           uint16_t *out_chip_id) {
    uint32_t words[4];
    uint32_t count = 0u;
    int rc;

    if (!camss_io_valid(io) || out_chip_id == NULL || master > 1u || timeout_polls == 0u) {
        return CAMSS_ERR_INVAL;
    }
    if (!camss_is_allowed_cci_base(cci_base)) {
        return CAMSS_ERR_PERM;
    }
    rc = camss_cci_build_id_read_frame(slave_7bit, reg_addr, words, 4u, &count);
    if (rc != CAMSS_OK) {
        return rc;
    }

    uint32_t q_load    = (master == 0u) ? CCI_I2C_M0_Q0_LOAD_DATA     : CCI_I2C_M1_Q0_LOAD_DATA;
    uint32_t q_exec    = (master == 0u) ? CCI_I2C_M0_Q0_EXEC_WORD_CNT : CCI_I2C_M1_Q0_EXEC_WORD_CNT;
    uint32_t rd_data   = (master == 0u) ? CCI_I2C_M0_READ_DATA        : CCI_I2C_M1_READ_DATA;
    uint32_t rd_lvl    = (master == 0u) ? CCI_I2C_M0_READ_BUF_LEVEL   : CCI_I2C_M1_READ_BUF_LEVEL;
    uint32_t done_mask = (master == 0u) ? CCI_IRQ_M0_RD_DONE          : CCI_IRQ_M1_RD_DONE;
    uint32_t nack_mask = (master == 0u) ? CCI_IRQ_M0_Q0_NACK_ERR      : CCI_IRQ_M1_Q0_NACK_ERR;
    uint32_t start_bit = (master == 0u) ? (1u << 0)                   : (1u << 2);
    uint32_t halt_bit  = (master == 0u) ? 1u                          : 4u;

    io->write32(io->ctx, cci_base, CCI_IRQ_CLEAR_0, 0xffffffffu);
    io->write32(io->ctx, cci_base, CCI_IRQ_GLOBAL_CLEAR_CMD, 1u);
    for (uint32_t i = 0u; i < count; i++) {
        io->write32(io->ctx, cci_base, q_load, words[i]);
    }
    io->write32(io->ctx, cci_base, q_exec, count);
    camss_dsb(io);
    io->write32(io->ctx, cci_base, CCI_QUEUE_START, start_bit);

    uint32_t st = 0u;
    uint32_t got_done = 0u;
    for (uint32_t i = 0u; i < timeout_polls; i++) {
        st = io->read32(io->ctx, cci_base, CCI_IRQ_STATUS_0);
        if ((st & nack_mask) != 0u) {
            io->write32(io->ctx, cci_base, CCI_HALT_REQ, halt_bit);
            io->write32(io->ctx, cci_base, CCI_IRQ_CLEAR_0, st);
            io->write32(io->ctx, cci_base, CCI_IRQ_GLOBAL_CLEAR_CMD, 1u);
            return CAMSS_ERR_NACK;
        }
        if ((st & done_mask) != 0u) {
            got_done = 1u;
            break;
        }
        camss_udelay(io, 10u);
    }
    if (!got_done) {
        io->write32(io->ctx, cci_base, CCI_HALT_REQ, halt_bit);
        return CAMSS_ERR_TIMEOUT;
    }

    uint32_t avail = io->read32(io->ctx, cci_base, rd_lvl);
    if (avail < 2u) {
        io->write32(io->ctx, cci_base, CCI_IRQ_CLEAR_0, st);
        io->write32(io->ctx, cci_base, CCI_IRQ_GLOBAL_CLEAR_CMD, 1u);
        return CAMSS_ERR_IO;
    }
    uint8_t hi = (uint8_t)(io->read32(io->ctx, cci_base, rd_data) & 0xffu);
    uint8_t lo = (uint8_t)(io->read32(io->ctx, cci_base, rd_data) & 0xffu);
    io->write32(io->ctx, cci_base, CCI_IRQ_CLEAR_0, st);
    io->write32(io->ctx, cci_base, CCI_IRQ_GLOBAL_CLEAR_CMD, 1u);

    *out_chip_id = (uint16_t)(((uint16_t)hi << 8) | (uint16_t)lo);
    return CAMSS_OK;
}

int camss_probe_sensors_cci(const struct camss_io_ops *io, uint32_t probe_mode,
                            uint64_t cci_base, uint8_t cci_master,
                            enum camss_cci_mode cci_mode,
                            uint32_t timeout_polls, uint8_t pmh0110_mux_ready,
                            uint8_t sensor_mask, struct camss_probe_ctx *out) {
    if (out == NULL) {
        return CAMSS_ERR_INVAL;
    }
    camss_memzero(out, sizeof(*out));
    out->boot_arg_mode = probe_mode;
    out->cci_base = cci_base;
    out->cci_master = cci_master;
    out->cci_mode = cci_mode;
    out->pmh0110_mux_ready = pmh0110_mux_ready ? 1u : 0u;
    out->sensor_mask = (uint8_t)(sensor_mask & CAMSS_SENSOR_MASK_ALL);
    out->pmic_rail_mutations = 0u; /* Hard invariant: ZERO PMIC voltage rail writes */

    /* Default camss_probe=0: immediate no-op BEFORE touching io ops (zero MMIO!). */
    if (probe_mode == CAMSS_PROBE_MODE_OFF) {
        out->state = CAMSS_PROBE_ST_DISABLED;
        return CAMSS_OK;
    }
    if (probe_mode != CAMSS_PROBE_MODE_ID_SCAN &&
        probe_mode != CAMSS_PROBE_MODE_RDI0_CONTRACT) {
        out->state = CAMSS_PROBE_ST_ERROR;
        return CAMSS_ERR_INVAL;
    }
    if (!camss_io_valid(io) || cci_master > 1u || timeout_polls == 0u) {
        out->state = CAMSS_PROBE_ST_ERROR;
        return CAMSS_ERR_INVAL;
    }
    if (!camss_is_allowed_cci_base(cci_base)) {
        out->state = CAMSS_PROBE_ST_ERROR;
        return CAMSS_ERR_PERM;
    }

    /* Cold-boot SError guard: if CAM_CC TITAN_TOP_GDSCR explicitly reports SW_COLLAPSE=1,
     * refuse unclocked CCI0/CCI1 MMIO before issuing CCI_RESET_CMD. */
    uint32_t titan_top = io->read32(io->ctx, VENICE_CAM_CC_BASE, CAMCC_TITAN_TOP_GDSCR);
    if ((titan_top & CAMCC_GDSCR_SW_COLLAPSE) != 0u) {
        out->state = CAMSS_PROBE_ST_ERROR;
        return CAMSS_ERR_STATE;
    }

    /* Counted CCI init (1 reset + 5 timing + 3 irq = 9 writes) */
    int rc = camss_cci_init(io, cci_base, cci_master, cci_mode);
    if (rc != CAMSS_OK) {
        out->state = CAMSS_PROBE_ST_ERROR;
        return rc;
    }
    out->mmio_ops_issued += 9u;

    for (uint32_t i = 0u; i < VENICE_SENSOR_COUNT; i++) {
        const struct camss_sensor_probe_meta *m = &g_venice_probe_meta[i];
        struct camss_sensor_probe_result *r = &out->results[i];
        r->cell_index = m->cell_index;
        r->i2c_bus_num = m->i2c_bus_num;
        r->slave_7bit = m->i2c_addr_7bit;
        r->chip_id_reg = m->chip_id_reg;
        r->expected_id = m->expected_chip_id;
        r->id_mask = m->id_mask;
        r->candidates = m->candidates;

        if ((out->sensor_mask & (1u << i)) == 0u) {
            r->state = CAMSS_PROBE_ST_UNPROBED;
            continue;
        }
        /* rear_wide (0xbf89) requires external PMH0110 GPIO13 CAM_I3CSELECT mux. */
        if (m->requires_pmh0110_i3c_mux != 0u && out->pmh0110_mux_ready == 0u) {
            r->pmh0110_mux_blocked = 1u;
            r->cci_rc = CAMSS_ERR_STATE;
            r->state = CAMSS_PROBE_ST_MUX_REQUIRED;
            out->sensors_mux_blocked++;
            continue;
        }

        uint16_t read_id = 0u;
        int irc = camss_cci_read_chip_id(io, cci_base, cci_master,
                                         m->i2c_addr_7bit, m->chip_id_reg,
                                         timeout_polls, &read_id);
        out->sensors_probed++;
        out->mmio_ops_issued += 14u;
        r->cci_rc = irc;
        r->read_id = read_id;

        if (irc == CAMSS_OK) {
            if ((read_id & m->id_mask) == (m->expected_chip_id & m->id_mask)) {
                r->matched = 1u;
                r->state = CAMSS_PROBE_ST_MATCHED;
                out->sensors_matched++;
            } else {
                /* Detect single-bus 0x10 address collision between rear_wide (0xbf89 on i2c14)
                 * and front (0x5144 on i2c9) when probed on a single unmuxed CCI master. */
                int is_dup_0x10_collision = 0;
                for (uint32_t j = 0u; j < VENICE_SENSOR_COUNT; j++) {
                    if (j != i &&
                        g_venice_probe_meta[j].i2c_addr_7bit == m->i2c_addr_7bit &&
                        (read_id & g_venice_probe_meta[j].id_mask) ==
                        (g_venice_probe_meta[j].expected_chip_id & g_venice_probe_meta[j].id_mask)) {
                        is_dup_0x10_collision = 1;
                        break;
                    }
                }
                r->cci_rc = CAMSS_ERR_MISMATCH;
                r->state = is_dup_0x10_collision ? CAMSS_PROBE_ST_BUS_COLLISION : CAMSS_PROBE_ST_MISMATCH;
                out->sensors_mismatch++;
            }
        } else if (irc == CAMSS_ERR_NACK) {
            r->state = CAMSS_PROBE_ST_NACK_ABSENT;
            out->sensors_nack++;
        } else if (irc == CAMSS_ERR_TIMEOUT) {
            r->state = CAMSS_PROBE_ST_TIMEOUT;
            out->sensors_timeout++;
        } else {
            r->state = CAMSS_PROBE_ST_ERROR;
        }
    }

    out->state = CAMSS_PROBE_ST_COMPLETE;
    return CAMSS_OK;
}

int camss_boot_probe_from_args(const struct camss_io_ops *io, uint64_t cci_base,
                               uint8_t cci_master, uint32_t timeout_polls,
                               uint8_t pmh0110_mux_ready,
                               struct camss_probe_ctx *out) {
    uint32_t mode = CAMSS_PROBE_MODE_OFF;
    int present = PE_parse_boot_argn(CAMSS_BOOT_ARG_PROBE, &mode, (int)sizeof(mode));
    if (present == 0) {
        mode = CAMSS_PROBE_MODE_OFF;
    }
    return camss_probe_sensors_cci(io, mode, cci_base, cci_master,
                                   CAMSS_CCI_400KHZ, timeout_polls,
                                   pmh0110_mux_ready, CAMSS_SENSOR_MASK_ALL, out);
}

int camss_raw10_to_nv12_preview_checked(const uint8_t *raw10, uint32_t raw_cap,
                                        uint32_t raw_stride, uint32_t width,
                                        uint32_t height, uint8_t bayer_order,
                                        const struct camss_preview_surface_desc *surf,
                                        uint8_t *nv12_out, uint32_t nv12_cap) {
    if (raw10 == NULL || height == 0u || height > IFE_RDI_MAX_HEIGHT) {
        return CAMSS_ERR_INVAL;
    }
    uint64_t raw_needed = (uint64_t)raw_stride * (uint64_t)height;
    if (raw_needed == 0ULL || raw_needed > (uint64_t)raw_cap) {
        return CAMSS_ERR_RANGE;
    }
    return camss_raw10_to_nv12_preview(raw10, raw_stride, width, height,
                                       bayer_order, surf, nv12_out, nv12_cap);
}

int camss_rdi0_build_csid_phy_plan(uint8_t cell_index,
                                   struct camss_csiphy_cfg *out_phy,
                                   struct camss_csid_rdi_cfg *out_csid,
                                   uint64_t *out_phy_base,
                                   uint64_t *out_csid_base,
                                   uint64_t *out_ife_base) {
    if (cell_index >= VENICE_SENSOR_COUNT ||
        out_phy == NULL || out_csid == NULL ||
        out_phy_base == NULL || out_csid_base == NULL || out_ife_base == NULL) {
        return CAMSS_ERR_INVAL;
    }
    const struct camss_sensor_probe_meta *m = &g_venice_probe_meta[cell_index];
    camss_memzero(out_phy, sizeof(*out_phy));
    camss_memzero(out_csid, sizeof(*out_csid));

    out_phy->mode = CAMSS_PHY_DPHY;
    out_phy->num_data_lanes = 4u;
    out_phy->clk_lane_pos = 7u;
    out_phy->lane_assign = 0x4321u;
    out_phy->link_freq_mhz = 1500u;
    out_phy->timer_clk_mhz = 300u;

    out_csid->rdi_path = 0u; /* RDI0 */
    out_csid->vc = 0u;
    out_csid->csi_dt = MIPI_CSI2_DT_RAW10;
    out_csid->subsample_period = 0u;
    out_csid->subsample_pattern = 0u;
    out_csid->enable_crop = 0u;

    *out_phy_base = m->csiphy_base;
    /* Route through CSID-Lite0 / IFE-Lite0 for raw RDI0 bring-up (no CamX/ICP). */
    *out_csid_base = (cell_index <= 1u) ? VENICE_CAM_CSID_LITE0_BASE : VENICE_CAM_CSID_LITE1_BASE;
    *out_ife_base  = (cell_index <= 1u) ? VENICE_CAM_IFE_LITE0_BASE  : VENICE_CAM_IFE_LITE1_BASE;
    return CAMSS_OK;
}

int camss_rdi0_delivery_init(struct camss_rdi0_delivery_ring *dr,
                             uint32_t probe_mode, uint8_t sensor_idx,
                             uint8_t bayer_order, uint64_t ife_base,
                             uint64_t iova_min, uint64_t iova_max,
                             uint32_t width, uint32_t height,
                             const uint64_t *slot_iovas,
                             const uint64_t *slot_sizes,
                             uint32_t slot_count) {
    if (dr == NULL || sensor_idx >= VENICE_SENSOR_COUNT || bayer_order > CAMSS_BAYER_BGGR) {
        return CAMSS_ERR_INVAL;
    }
    camss_memzero(dr, sizeof(*dr));
    dr->boot_arg_mode = probe_mode;
    dr->sensor_idx = sensor_idx;
    dr->bayer_order = bayer_order;
    dr->chip_id = g_venice_probe_meta[sensor_idx].expected_chip_id;
    dr->live_hw_verified = 0u;

    if (probe_mode == CAMSS_PROBE_MODE_OFF) {
        return CAMSS_OK; /* Default 0: inert, zero MMIO, zero ring arming. */
    }
    if (probe_mode != CAMSS_PROBE_MODE_ID_SCAN &&
        probe_mode != CAMSS_PROBE_MODE_RDI0_CONTRACT) {
        return CAMSS_ERR_INVAL;
    }
    if ((width & 3u) != 0u || (height & 1u) != 0u) {
        return CAMSS_ERR_ALIGN;
    }

    int rc = camss_build_preview_surface_desc(width, height, sensor_idx, &dr->nv12_surf);
    if (rc != CAMSS_OK) {
        return rc;
    }
    return camss_rdi_ring_init(&dr->rdi, ife_base, 0u /* WM0 / RDI0 */,
                               iova_min, iova_max,
                               width, height, CAMSS_FMT_RAW10_MIPI,
                               slot_iovas, slot_sizes, slot_count);
}

int camss_rdi0_delivery_step_raw10(const struct camss_io_ops *io,
                                   struct camss_rdi0_delivery_ring *dr,
                                   const uint8_t *raw10_cpu_va, uint32_t raw_cap,
                                   uint8_t *nv12_out, uint32_t nv12_cap,
                                   uint64_t now_ts,
                                   struct camss_rdi0_delivery_desc *out_desc) {
    if (dr == NULL) {
        return CAMSS_ERR_INVAL;
    }
    if (dr->boot_arg_mode == CAMSS_PROBE_MODE_OFF) {
        return CAMSS_ERR_STATE; /* Default 0: ZERO MMIO! */
    }
    if (!camss_io_valid(io) || raw10_cpu_va == NULL || nv12_out == NULL) {
        return CAMSS_ERR_INVAL;
    }
    if ((uint64_t)raw_cap < dr->rdi.frame_bytes || nv12_cap < dr->nv12_surf.total_bytes) {
        dr->convert_errors++;
        return CAMSS_ERR_RANGE;
    }

    uint64_t ovf_before = dr->rdi.overflow_irqs;
    uint32_t ready_slot = CAMSS_RING_MAX_SLOTS;
    int rc = camss_rdi_ring_handle_irq(io, &dr->rdi, now_ts, &ready_slot);
    if (rc != CAMSS_OK) {
        return rc;
    }

    uint32_t slot_idx = CAMSS_RING_MAX_SLOTS;
    rc = camss_rdi_ring_acquire(&dr->rdi, &slot_idx);
    if (rc != CAMSS_OK) {
        return rc;
    }

    int crc = camss_raw10_to_nv12_preview_checked(raw10_cpu_va, raw_cap,
                                                  dr->rdi.stride,
                                                  dr->rdi.width, dr->rdi.height,
                                                  dr->bayer_order,
                                                  &dr->nv12_surf,
                                                  nv12_out, nv12_cap);
    if (crc != CAMSS_OK) {
        dr->convert_errors++;
        (void)camss_rdi_ring_release(&dr->rdi, slot_idx);
        return crc;
    }

    const struct camss_sensor_probe_meta *m = &g_venice_probe_meta[dr->sensor_idx];
    struct camss_rdi0_delivery_desc d;
    camss_memzero(&d, sizeof(d));
    d.magic = CAMSS_RDI0_DELIV_MAGIC;
    d.version = CAMSS_RDI0_DELIV_VERSION;
    d.flags = dr->live_hw_verified ? CAMSS_DELIV_FLAG_LIVE_HW : CAMSS_DELIV_FLAG_CONTRACT_ONLY;
    if (dr->rdi.overflow_irqs > ovf_before) {
        d.flags |= CAMSS_DELIV_FLAG_OVERFLOW_SEEN;
    }
    if (m->is_ambiguous_ab != 0u) {
        d.flags |= CAMSS_DELIV_FLAG_AMBIGUOUS_MOD;
    }
    d.sensor_idx = dr->sensor_idx;
    d.rdi_path = 0u;
    d.wm_index = (uint8_t)dr->rdi.wm_index;
    d.vc = 0u;
    d.csi_dt = MIPI_CSI2_DT_RAW10;
    d.bayer_order = dr->bayer_order;
    d.chip_id = dr->chip_id;
    d.sequence = dr->rdi.slots[slot_idx].sequence;
    d.timestamp = dr->rdi.slots[slot_idx].timestamp;
    d.raw_iova = dr->rdi.slots[slot_idx].iova;
    d.raw_stride = dr->rdi.stride;
    d.raw_bytes = dr->rdi.frame_bytes;
    d.nv12_surf = dr->nv12_surf;
    d.candidates = m->candidates;

    (void)camss_fill_rwframe_hdr(&d.rwframe, &dr->rdi, slot_idx,
                                 dr->sensor_idx, dr->bayer_order,
                                 64u, m->candidates);

    /* Enqueue into bounded delivery ring; drop oldest on consumer stall */
    if (dr->count >= CAMSS_RING_MAX_SLOTS) {
        dr->head = (dr->head + 1u) % CAMSS_RING_MAX_SLOTS;
        dr->count--;
        dr->dropped++;
    }
    dr->pending[dr->tail] = d;
    dr->tail = (dr->tail + 1u) % CAMSS_RING_MAX_SLOTS;
    dr->count++;
    dr->delivered++;

    if (out_desc != NULL) {
        *out_desc = d;
    }
    return camss_rdi_ring_release(&dr->rdi, slot_idx);
}

int camss_rdi0_delivery_pop(struct camss_rdi0_delivery_ring *dr,
                            struct camss_rdi0_delivery_desc *out_desc) {
    if (dr == NULL || out_desc == NULL) {
        return CAMSS_ERR_INVAL;
    }
    if (dr->count == 0u) {
        return CAMSS_ERR_BUSY;
    }
    *out_desc = dr->pending[dr->head];
    dr->head = (dr->head + 1u) % CAMSS_RING_MAX_SLOTS;
    dr->count--;
    return CAMSS_OK;
}

int camss_rdi0_delivery_quiesce(const struct camss_io_ops *io,
                                struct camss_rdi0_delivery_ring *dr,
                                uint64_t csid_base, uint8_t rdi_path,
                                uint64_t phy_base, uint32_t timeout_polls) {
    if (dr == NULL) {
        return CAMSS_ERR_INVAL;
    }
    dr->head = 0u;
    dr->tail = 0u;
    dr->count = 0u;
    if (dr->boot_arg_mode == CAMSS_PROBE_MODE_OFF) {
        return CAMSS_OK; /* Default 0: ZERO MMIO! */
    }
    return camss_pipeline_quiesce(io, &dr->rdi, csid_base, rdi_path, phy_base, timeout_polls);
}

/* =========================================================================
 * Round 2 Hardware Audit: CAM_CC GDSC/CBCR Power-Up & SError Preflight +
 * Multi-Bus Duplicate 0x10 Sensor Routing Guard
 * ========================================================================= */
static uint32_t camss_csiphy_cbcr_off(uint8_t csiphy_index) {
    switch (csiphy_index) {
    case 0u: return CAMCC_CSIPHY0_CBCR;
    case 1u: return CAMCC_CSIPHY1_CBCR;
    case 2u: return CAMCC_CSIPHY2_CBCR;
    case 3u: return CAMCC_CSIPHY3_CBCR;
    case 4u: return CAMCC_CSIPHY4_CBCR;
    default: return 0u;
    }
}

static int camss_enable_gdsc_and_wait(const struct camss_io_ops *io,
                                      uint32_t gdscr_off,
                                      uint32_t timeout_polls) {
    uint32_t v = io->read32(io->ctx, VENICE_CAM_CC_BASE, gdscr_off);
    if ((v & CAMCC_GDSCR_PWR_ON) != 0u && (v & CAMCC_GDSCR_SW_COLLAPSE) == 0u) {
        return CAMSS_OK;
    }
    v &= ~CAMCC_GDSCR_SW_COLLAPSE;
    io->write32(io->ctx, VENICE_CAM_CC_BASE, gdscr_off, v);
    camss_dsb(io);
    for (uint32_t i = 0u; i < timeout_polls; i++) {
        uint32_t st = io->read32(io->ctx, VENICE_CAM_CC_BASE, gdscr_off);
        if ((st & CAMCC_GDSCR_PWR_ON) != 0u) {
            return CAMSS_OK;
        }
        camss_udelay(io, 10u);
    }
    return CAMSS_ERR_TIMEOUT;
}

static int camss_enable_cbcr_and_wait(const struct camss_io_ops *io,
                                      uint32_t cbcr_off,
                                      uint32_t timeout_polls) {
    uint32_t v = io->read32(io->ctx, VENICE_CAM_CC_BASE, cbcr_off);
    v |= CAMCC_CBCR_CLK_ENABLE;
    io->write32(io->ctx, VENICE_CAM_CC_BASE, cbcr_off, v);
    camss_dsb(io);
    for (uint32_t i = 0u; i < timeout_polls; i++) {
        uint32_t st = io->read32(io->ctx, VENICE_CAM_CC_BASE, cbcr_off);
        if ((st & CAMCC_CBCR_CLK_OFF) == 0u) {
            return CAMSS_OK;
        }
        camss_udelay(io, 5u);
    }
    return CAMSS_ERR_TIMEOUT;
}

int camss_camcc_enable_rdi_power(const struct camss_io_ops *io,
                                 uint8_t csiphy_index,
                                 uint8_t enable_cci_mask,
                                 uint32_t timeout_polls) {
    uint32_t phy_cbcr;
    int rc;

    if (!camss_io_valid(io) || csiphy_index > 4u || timeout_polls == 0u) {
        return CAMSS_ERR_INVAL;
    }
    phy_cbcr = camss_csiphy_cbcr_off(csiphy_index);

    /* Mandatory SM8950 power sequence:
     *   1. Titan Top GDSC -> Titan Top CX GDSC
     *   2. TOP_FAST_AHB -> CAMNOC_RT_AXI + CAMNOC_NRT_AXI
     *   3. IFE_LITE AHB + CSID + CLK
     *   4. Selected CSIPHY CBCR + optional CCI0/CCI1 CBCRs */
    rc = camss_enable_gdsc_and_wait(io, CAMCC_TITAN_TOP_GDSCR, timeout_polls);
    if (rc != CAMSS_OK) return rc;
    rc = camss_enable_gdsc_and_wait(io, CAMCC_TITAN_TOP_CX_GDSCR, timeout_polls);
    if (rc != CAMSS_OK) return rc;

    const uint32_t core_cbcrs[] = {
        CAMCC_TOP_FAST_AHB_CBCR,
        CAMCC_CAMNOC_RT_AXI_CBCR,
        CAMCC_CAMNOC_NRT_AXI_CBCR,
        CAMCC_IFE_LITE_AHB_CBCR,
        CAMCC_IFE_LITE_CSID_CBCR,
        CAMCC_IFE_LITE_CLK_CBCR,
        phy_cbcr,
    };
    for (uint32_t i = 0u; i < (uint32_t)(sizeof(core_cbcrs) / sizeof(core_cbcrs[0])); i++) {
        rc = camss_enable_cbcr_and_wait(io, core_cbcrs[i], timeout_polls);
        if (rc != CAMSS_OK) return rc;
    }
    if ((enable_cci_mask & 0x01u) != 0u) {
        rc = camss_enable_cbcr_and_wait(io, CAMCC_CCI_0_CBCR, timeout_polls);
        if (rc != CAMSS_OK) return rc;
    }
    if ((enable_cci_mask & 0x02u) != 0u) {
        rc = camss_enable_cbcr_and_wait(io, CAMCC_CCI_1_CBCR, timeout_polls);
        if (rc != CAMSS_OK) return rc;
    }
    return CAMSS_OK;
}

int camss_camcc_preflight_ready(const struct camss_io_ops *io,
                                uint64_t target_mmio_base) {
    uint32_t cbcr_off = 0u;
    uint32_t extra_gdscr = 0u;

    if (!camss_io_valid(io)) {
        return CAMSS_ERR_INVAL;
    }
    if (target_mmio_base == VENICE_CAM_CCI0_BASE) {
        cbcr_off = CAMCC_CCI_0_CBCR;
    } else if (target_mmio_base == VENICE_CAM_CCI1_BASE) {
        cbcr_off = CAMCC_CCI_1_CBCR;
    } else if (target_mmio_base == VENICE_CAM_CSIPHY0_BASE) {
        cbcr_off = CAMCC_CSIPHY0_CBCR;
    } else if (target_mmio_base == VENICE_CAM_CSIPHY1_BASE) {
        cbcr_off = CAMCC_CSIPHY1_CBCR;
    } else if (target_mmio_base == VENICE_CAM_CSIPHY2_BASE) {
        cbcr_off = CAMCC_CSIPHY2_CBCR;
    } else if (target_mmio_base == VENICE_CAM_CSIPHY3_BASE) {
        cbcr_off = CAMCC_CSIPHY3_CBCR;
    } else if (target_mmio_base == VENICE_CAM_CSIPHY4_BASE) {
        cbcr_off = CAMCC_CSIPHY4_CBCR;
    } else if (target_mmio_base == VENICE_CAM_CSID_LITE0_BASE ||
               target_mmio_base == VENICE_CAM_CSID_LITE1_BASE) {
        cbcr_off = CAMCC_IFE_LITE_CSID_CBCR;
    } else if (target_mmio_base == VENICE_CAM_IFE_LITE0_BASE ||
               target_mmio_base == VENICE_CAM_IFE_LITE1_BASE) {
        cbcr_off = CAMCC_IFE_LITE_CLK_CBCR;
    } else if (target_mmio_base == VENICE_CAM_IFE0_BASE ||
               target_mmio_base == VENICE_CAM_CSID0_BASE) {
        cbcr_off = CAMCC_TOP_FAST_AHB_CBCR;
        extra_gdscr = CAMCC_TFE_0_GDSCR;
    } else if (target_mmio_base == VENICE_CAM_IFE1_BASE ||
               target_mmio_base == VENICE_CAM_CSID1_BASE) {
        cbcr_off = CAMCC_TOP_FAST_AHB_CBCR;
        extra_gdscr = CAMCC_TFE_1_GDSCR;
    } else if (target_mmio_base == VENICE_CAM_IFE2_BASE ||
               target_mmio_base == VENICE_CAM_CSID2_BASE) {
        cbcr_off = CAMCC_TOP_FAST_AHB_CBCR;
        extra_gdscr = CAMCC_TFE_2_GDSCR;
    } else {
        return CAMSS_ERR_PERM;
    }

    uint32_t top = io->read32(io->ctx, VENICE_CAM_CC_BASE, CAMCC_TITAN_TOP_GDSCR);
    if ((top & CAMCC_GDSCR_PWR_ON) == 0u || (top & CAMCC_GDSCR_SW_COLLAPSE) != 0u) {
        return CAMSS_ERR_STATE;
    }
    if (extra_gdscr != 0u) {
        uint32_t sub = io->read32(io->ctx, VENICE_CAM_CC_BASE, extra_gdscr);
        if ((sub & CAMCC_GDSCR_PWR_ON) == 0u || (sub & CAMCC_GDSCR_SW_COLLAPSE) != 0u) {
            return CAMSS_ERR_STATE;
        }
    }
    uint32_t ahb = io->read32(io->ctx, VENICE_CAM_CC_BASE, CAMCC_TOP_FAST_AHB_CBCR);
    if ((ahb & CAMCC_CBCR_CLK_ENABLE) == 0u || (ahb & CAMCC_CBCR_CLK_OFF) != 0u) {
        return CAMSS_ERR_STATE;
    }
    uint32_t cb = io->read32(io->ctx, VENICE_CAM_CC_BASE, cbcr_off);
    if ((cb & CAMCC_CBCR_CLK_ENABLE) == 0u || (cb & CAMCC_CBCR_CLK_OFF) != 0u) {
        return CAMSS_ERR_STATE;
    }
    return CAMSS_OK;
}

int camss_validate_sensor_bus_routing(uint8_t sensor_mask,
                                      const uint64_t *bus_bases,
                                      const uint8_t *bus_masters,
                                      uint8_t pmh0110_mux_per_sensor) {
    if (bus_bases == NULL || bus_masters == NULL) {
        return CAMSS_ERR_INVAL;
    }
    sensor_mask &= CAMSS_SENSOR_MASK_ALL;
    for (uint32_t i = 0u; i < VENICE_SENSOR_COUNT; i++) {
        if ((sensor_mask & (1u << i)) == 0u) {
            continue;
        }
        uint64_t bi = bus_bases[i];
        int is_cci = camss_is_allowed_cci_base(bi);
        int is_geni = (bi == VENICE_I2C8_BASE || bi == VENICE_I2C9_BASE ||
                       bi == VENICE_I2C14_BASE || bi == VENICE_I2C15_BASE);
        if (!is_cci && !is_geni) {
            return CAMSS_ERR_PERM;
        }
        if (is_cci && bus_masters[i] > 1u) {
            return CAMSS_ERR_INVAL;
        }
        if (is_geni && (bus_masters[i] != 0u || bi != g_venice_probe_meta[i].i2c_base)) {
            return CAMSS_ERR_INVAL;
        }
        /* Reject mapping two same-7bit-address sensors (e.g. sensor0 & sensor1 at 0x10)
         * onto the same physical bus+master unless externally muxed per transaction. */
        for (uint32_t j = 0u; j < i; j++) {
            if ((sensor_mask & (1u << j)) == 0u) {
                continue;
            }
            if (g_venice_probe_meta[i].i2c_addr_7bit == g_venice_probe_meta[j].i2c_addr_7bit &&
                bus_bases[i] == bus_bases[j] &&
                bus_masters[i] == bus_masters[j] &&
                pmh0110_mux_per_sensor == 0u) {
                return CAMSS_ERR_STATE;
            }
        }
    }
    return CAMSS_OK;
}

int camss_validate_dma_pa_and_iova(uint64_t phys_pa, uint64_t iova,
                                   uint64_t size_bytes, uint8_t smmu_s1_mapped) {
    if (phys_pa == 0ULL || iova == 0ULL || size_bytes == 0ULL) {
        return CAMSS_ERR_INVAL;
    }
    if (((phys_pa | iova | size_bytes) & (uint64_t)(VENICE_IFE_PAGE_ALIGN - 1u)) != 0ULL) {
        return CAMSS_ERR_ALIGN;
    }
    /* apps_smmu@15000000 runs with USFCFG=1 (SCR0=0x00280406), and High DRAM Banks 1..3
     * [0x880000000, 0xb00000000) exceed 36-bit IFE WM addressing without Stage-1 SMMU! */
    if (smmu_s1_mapped == 0u) {
        return CAMSS_ERR_STATE;
    }
    int in_low_dram = (phys_pa >= VENICE_DRAM_LOW_BASE &&
                       phys_pa < VENICE_DRAM_LOW_END &&
                       size_bytes <= VENICE_DRAM_LOW_END - phys_pa);
    int in_high_dram = (phys_pa >= VENICE_DRAM_HIGH_BASE &&
                        phys_pa < VENICE_DRAM_HIGH_END &&
                        size_bytes <= VENICE_DRAM_HIGH_END - phys_pa);
    if (!in_low_dram && !in_high_dram) {
        return CAMSS_ERR_RANGE;
    }
    if (iova < VENICE_IFE_IOVA_START || iova >= VENICE_IFE_IOVA_END) {
        return CAMSS_ERR_RANGE;
    }
    if (size_bytes > VENICE_IFE_IOVA_END - iova) {
        return CAMSS_ERR_OVERFLOW;
    }
    return CAMSS_OK;
}
