// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef FIG_AOP_WINDOW_H
#define FIG_AOP_WINDOW_H
/* Matched QMP transport: the stock kernel runs at HZ=250. All three
 * handshake waits and the TX wait use 250 ticks each. No retry, no local
 * clear and no extension of the loader return deadline. The pre-existing
 * 16 messages are the only allowed transactions. */
#include <stdint.h>
#include <stdbool.h>
enum { FIG_WAIT_US=1000000u, FIG_AOP_POLL_US=100u, FIG_AOP_WAITS=3, FIG_AOP_REQUESTS=16 };
struct fig_aop_window {
    uint32_t ack_mask, max_us, sum_us, open_mask, open_max_us, previous_slow;
};
static inline bool fig_aop_elapsed(uint64_t start,uint64_t now,uint32_t *elapsed)
{
    if (now<start || now-start>FIG_WAIT_US) return false;
    *elapsed=(uint32_t)(now-start);
    return true;
}
static inline bool fig_aop_done(struct fig_aop_window *w,bool initial,
                                unsigned index,uint64_t start,uint64_t now)
{
    uint32_t us;
    if (!w || index>=(initial?FIG_AOP_WAITS:FIG_AOP_REQUESTS) ||
        !fig_aop_elapsed(start,now,&us)) return false;
    const uint32_t bit=1u<<index;
    if (initial) {
        if (w->ack_mask || w->open_mask!=bit-1u) return false;
        w->open_mask|=bit;
        if (us>w->open_max_us) w->open_max_us=us;
    } else {
        if ((w->open_mask && w->open_mask!=7u) || w->ack_mask!=bit-1u) return false;
        w->ack_mask|=bit;
        w->sum_us+=us;
        if (us>w->max_us) w->max_us=us;
    }
    if (us>250000u) ++w->previous_slow;
    return true;
}
#endif
