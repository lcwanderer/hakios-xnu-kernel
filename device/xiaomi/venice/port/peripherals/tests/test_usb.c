/* SPDX-License-Identifier: MIT */
#include "usb/tx_queue.h"
#include <stdio.h>
#include <assert.h>
#include <string.h>

struct sink { unsigned calls; uint32_t lengths[3]; };
static void collect(void *context, const uint8_t *bytes, uint32_t length)
{
    struct sink *s = context;
    assert(s->calls < 3 && length == s->lengths[s->calls]);
    for (uint32_t i = 0; i < length; ++i)
        assert(bytes[i] == (uint8_t)(i + s->calls));
    s->calls++;
}

int main(void)
{
    struct venice_tx q = {0};
    uint8_t frame[VNCM_ETH_MAX_LEN], block[VNCM_NTB_MAX_SIZE], single[sizeof(block)];
    uint8_t params[28], link[8], speed[16];
    vncm_build_ntb_params(params, sizeof(block));
    assert(vncm_rd16_le(params) == 28 && vncm_rd32_le(params + 4) == sizeof(block));
    vncm_build_notif_conn(link, 1, true);
    assert(vncm_rd16_le(link + 2) == 1);
    vncm_build_notif_speed(speed, 1, 1000000);
    assert(vncm_rd32_le(speed + 8) == vncm_rd32_le(speed + 12));
    uint64_t epoch = venice_tx_open(&q);
    for (unsigned i = 0; i < sizeof(frame); ++i)
        frame[i] = (uint8_t)i;
    assert(!venice_tx_push(&q, epoch, frame, 13));
    assert(venice_tx_push(&q, epoch, frame, 64));
    assert(!venice_tx_batch(&q, epoch, block, 91));
    assert(venice_tx_batch(&q, epoch, block, sizeof(block)) == 92);
    assert(vncm_pack_ntb16(single, sizeof(single), 0, frame, 64) == 92);
    assert(!memcmp(single, block, 92));
    for (unsigned n = 0; n < 64; n++) {
        struct sink s = {.lengths = {15, 17, VNCM_ETH_MAX_LEN}};
        for (unsigned j = 0; j < 3; ++j) {
            for (unsigned i = 0; i < s.lengths[j]; ++i)
                frame[i] = (uint8_t)(i + j);
            assert(venice_tx_push(&q, epoch, frame, s.lengths[j]));
        }
        memset(block, 0xaa, sizeof(block));
        uint32_t size = venice_tx_batch(&q, epoch, block, sizeof(block));
        assert(size && vncm_rd16_le(block + 6) == n + 1);
        assert(vncm_unpack_ntb16(block, size, collect, &s) == 3 && s.calls == 3);
        assert(block[vncm_rd16_le(block + 20) + 15] == 0);
        assert(!venice_tx_batch(&q, epoch, block, sizeof(block)));
    }
    for (unsigned i = 0; i < VENICE_TX_SLOTS - 1; i++)
        assert(venice_tx_push(&q, epoch, frame, 16));
    assert(!venice_tx_push(&q, epoch, frame, 16));
    venice_tx_close(&q);
    assert(!venice_tx_batch(&q, epoch, block, sizeof(block)));
    uint64_t next = venice_tx_open(&q);
    assert(next != epoch && !venice_tx_push(&q, epoch, frame, 16));
    assert(!venice_tx_batch(&q, next, block, sizeof(block)));
    assert(venice_tx_push(&q, next, frame, 16));
    assert(!venice_tx_batch(&q, epoch, block, sizeof(block)));
    assert(venice_tx_batch(&q, next, block, sizeof(block)) == 44);
    assert(vncm_rd16_le(block + 6) == 0);
    puts("USB NTB16 round trips, wrap and reconnect tests passed");
}
