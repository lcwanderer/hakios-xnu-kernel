/* SPDX-License-Identifier: MIT */
#include "infrared/ir_spi_proto.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    struct ir_spi_state state;
    struct ir_carrier_timing period;
    static uint8_t bytes[40000];
    struct ir_bitstream bits = {.buf = bytes, .cap_bytes = sizeof(bytes)};
    ir_spi_init(&state, NULL);
    assert(ir_probe_compute_timing(&state.cfg, &period) == IR_OK);
    assert(period.spi_bits_per_cycle == 100 && period.high_bits == 33);
    assert(period.actual_carrier_hz == 38000 && period.low_bits == 67);
    const uint32_t pulse[] = {1000, 1000};
    assert(ir_spi_encode_raw(&state.cfg, pulse, 2, &bits) == IR_OK);
    assert(bits.total_us == 2000 && bits.bit_pos == 7600);
    for (unsigned i = 0; i < bits.bit_pos; ++i) {
        unsigned value = (bytes[i / 8] >> (7 - i % 8)) & 1u;
        assert(value == (i < 3800 && i % 100 < 33));
    }
    assert(ir_spi_encode_nec(&state.cfg, 0, 0, &bits) == IR_OK);
    assert(bits.total_us == 13500 + 33 * 562 + 16 * (562 + 1687));
    assert(ir_spi_encode_nec_repeat(&state.cfg, &bits) == IR_OK);
    assert(bits.total_us == 11812);
    assert(ir_spi_encode_rc5(&state.cfg, 0, 0, 0, &bits) == IR_OK);
    assert(bits.total_us == 27 * 889);
    assert(ir_spi_encode_rc5(&state.cfg, 0, 32, 1, &bits) == IR_ERR_EINVAL);
    bits.cap_bytes = 1;
    assert(ir_spi_encode_raw(&state.cfg, pulse, 2, &bits) == IR_ERR_NOSPC);
    ir_spi_record_tx(&state, 500);
    assert(ir_spi_can_tx(&state, 599, 1000) == IR_ERR_THERMAL_CAP);
    assert(ir_spi_can_tx(&state, 600, 1000) == IR_OK);
    puts("IR carrier, pulse duration and cooldown tests passed");
}
