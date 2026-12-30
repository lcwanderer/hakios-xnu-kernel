/* SPDX-License-Identifier: APSL-2.0 */
/* STA-only beacon timing. Use already validated managed-beacon input, not
 * broad reception. No network identity, TIM bitmap, or IEs are retained. */
#ifndef VENICE_STA1411_DTIM_H
#define VENICE_STA1411_DTIM_H
#include "venice_fig_scan.h"

struct sta1411_timing {
    uint64_t at_ms;
    uint32_t freq_mhz;
    uint16_t interval;
    uint8_t period;
};
/* Local freshness policy only, not an OEM timing default. */
#define STA1411_EVIDENCE_AGE_MS 30000u

static inline uint8_t
sta1411_period(const uint8_t *ie, uint16_t n)
{
    uint8_t period=0;
    if (!ie || n>VENICE_STA_ELEMENTS_MOST) return 0;
    while (n) {
        if (n<2u || ie[1]>n-2u) return 0;
        uint16_t size=(uint16_t)(2u+ie[1]);
        if (ie[0]==5u) {
            /* ID, len, DTIM count, period, bitmap control, >=1 bitmap byte */
            if (period || size<6u || size>256u || !ie[3] || ie[2]>=ie[3]) return 0;
            period=ie[3];
        }
        n=(uint16_t)(n-size);
        ie+=size;
    }
    return period;
}

static inline void
sta1411_observe(struct sta1411_timing *timings,
    const struct venice_fig_ap_table *tbl, const struct venice_fig_ap_parsed *ap,
    const uint8_t *frame, uint16_t len, uint64_t now, bool inserted)
{
    if (!timings || !tbl || !ap || !ap->valid) return;
    for (unsigned i=0;i<VENICE_FIG_AP_TABLE_CAP;++i) {
        const struct venice_fig_ap_entry *e=&tbl->entries[i];
        if (!e->used || e->last_seen_ms!=now || memcmp(e->bssid,ap->bssid,6u)) continue;
        struct sta1411_timing *s=&timings[i];
        if (inserted || s->freq_mhz!=e->freq_mhz || now<s->at_ms)
            *s=(struct sta1411_timing){0};
        if (ap->is_probe_resp) return;
        /* Ordinary infrastructure beacon only, never a different transmitter.
         * If an accepted beacon has ambiguous timing, invalidate older evidence. */
        *s=(struct sta1411_timing){0};
        if (!frame || len<36u || frame[0]!=0x80u || (frame[1]&3u)!=0u ||
            (ap->capability&3u)!=1u || ap->ie_off!=36u || (frame[10]&1u)!=0u ||
            !ap->beacon_interval || !ap->freq_mhz || ap->freq_mhz!=e->freq_mhz ||
            memcmp(frame+10u,ap->bssid,6u) || memcmp(frame+16u,ap->bssid,6u)) return;
        uint8_t period=sta1411_period(frame+36u,(uint16_t)(len-36u));
        if (period) *s=(struct sta1411_timing){now,ap->freq_mhz,ap->beacon_interval,period};
        return;
    }
}

static inline uint8_t
sta1411_select(const struct sta1411_timing *timings, unsigned slot,
               uint32_t freq_mhz, uint16_t interval, uint64_t now)
{
    if (!timings || slot>=VENICE_FIG_AP_TABLE_CAP) return 0;
    const struct sta1411_timing *s=&timings[slot];
    if (!s->period || s->freq_mhz!=freq_mhz || s->interval!=interval ||
        now<s->at_ms || now-s->at_ms>STA1411_EVIDENCE_AGE_MS) return 0;
    return s->period;
}
#endif
