/* SPDX-License-Identifier: MIT */
#ifndef VENICE_USB_TX_QUEUE_H
#define VENICE_USB_TX_QUEUE_H
#include "ntb16.h"

/* Standalone model of the NCM generation and close semantics. Callers
 * serialize queue operations. The kernel driver uses its own locks. */
#define VENICE_TX_SLOTS 8u
struct venice_tx {
    uint8_t slots[VENICE_TX_SLOTS][1536];
    uint16_t lengths[VENICE_TX_SLOTS];
    uint32_t head, tail;
    uint16_t sequence;
    uint64_t generation;
    bool connected;
};

static inline void venice_tx_close(struct venice_tx *q)
{
    q->connected = false;
    q->tail = q->head;
    q->sequence = 0;
}

static inline uint64_t venice_tx_open(struct venice_tx *q)
{
    if (q->connected)
        return q->generation;
    if (q->generation == UINT64_MAX)
        return 0;
    q->connected = true;
    return ++q->generation;
}

static inline bool venice_tx_push(struct venice_tx *q, uint64_t generation,
                                  const uint8_t *frame, uint32_t length)
{
    uint32_t next = (q->head + 1u) & (VENICE_TX_SLOTS - 1u);
    if (!q->connected || generation != q->generation || next == q->tail ||
        !frame || length < VNCM_ETH_MIN_LEN || length > VNCM_ETH_MAX_LEN)
        return false;
    for (uint32_t i = 0; i < length; ++i)
        q->slots[q->head][i] = frame[i];
    q->lengths[q->head] = (uint16_t)length;
    q->head = next;
    return true;
}

static inline uint32_t venice_tx_batch(struct venice_tx *q, uint64_t generation,
                                       uint8_t *dst, uint32_t capacity)
{
    if (!q->connected || generation != q->generation)
        return 0;
    uint32_t limit = capacity < VNCM_NTB_MAX_SIZE ? capacity : VNCM_NTB_MAX_SIZE;
    uint32_t bytes = vncm_pack_ntb16_multi(dst, limit, q->sequence,
        (const uint8_t (*)[1536])q->slots, q->lengths, VENICE_TX_SLOTS - 1u,
        q->head, &q->tail, NULL);
    if (bytes)
        ++q->sequence;
    return bytes;
}
#endif
