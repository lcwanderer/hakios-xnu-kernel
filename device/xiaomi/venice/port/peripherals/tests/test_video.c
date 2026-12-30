/* SPDX-License-Identifier: MIT */
#include "video/iris_packet.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    _Alignas(4) uint8_t bytes[256];
    struct iris_hfi_pkt_builder b;
    struct iris_hfi_pkt_view view;
    struct iris_hfi_packet p;
    const uint8_t *payload;
    uint32_t n, value;
    assert(iris_pkt_builder_init(&b, bytes, sizeof(bytes), 0, 0) == IRIS_OK);
    assert(iris_pkt_builder_add_u32(&b, 1, 0, 0, 1920) == IRIS_OK);
    assert(iris_pkt_builder_add_u64(&b, 2, 0, 0, 1080) == IRIS_OK);
    assert(iris_pkt_builder_add_none(&b, 3, 0, 0) == IRIS_OK);
    assert(iris_pkt_validate_and_open(&view, bytes, b.used_bytes) == IRIS_OK);
    assert(iris_pkt_next(&view, &p, &payload, &n) && n == 4 && p.packet_id == 1);
    memcpy(&value, payload, sizeof(value));
    assert(value == 1920);
    assert(iris_pkt_next(&view, &p, &payload, &n) && n == 8 && p.packet_id == 2);
    assert(iris_pkt_next(&view, &p, &payload, &n) && n == 0 && p.packet_id == 3);
    assert(!iris_pkt_next(&view, &p, &payload, &n));
    assert(iris_pkt_validate_and_open(&view, bytes, b.used_bytes-1) == -IRIS_ERR_MALFORMED);
    assert(iris_pkt_builder_init(&b, bytes, sizeof(struct iris_hfi_header), 0, 0) == IRIS_OK);
    assert(iris_pkt_builder_add_none(&b, 0, 0, 0) == -IRIS_ERR_OVERFLOW);
    puts("Iris packet packing and cursor tests passed");
}
