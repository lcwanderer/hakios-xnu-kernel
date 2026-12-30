/* SPDX-License-Identifier: APSL-2.0 */
/* Companion for the existing v214 transaction. No changes to filters,
 * peer state, authentication, credits, sleep mode or association deadlines. */
#ifndef VENICE_STA1411_UP_H
#define VENICE_STA1411_UP_H
#include <stdint.h>
#include <stdbool.h>
#define STA1411_PS_PARAM 0x9002u
#define STA1411_PS_TAG 0x6du
#define STA1411_PS_BODY 12u
#define STA1411_UAPSD_ID 4u
/* Only for the current legacy association request: no negotiated U-APSD AC.
 * Do not override a future QoS / WMM / HT handshake. */
static inline bool
sta1411_legacy_request(const uint8_t *request, uint16_t n)
{
    if (!request || n<30u || request[0]!=0 || (request[1]&3u)!=0 ||
        (request[25]&2u)!=0) return false;
    uint16_t pos=28u;
    unsigned count=0;
    while (pos<n) {
        if ((uint32_t)pos+2u>n) return false;
        unsigned type=request[pos],len=request[pos+1u];
        if ((uint32_t)pos+2u+len>n) return false;
        /* p202 emits exactly the common name, supported/extended rates
         * and (when applicable) the negotiated RSN information element. */
        if (type==1u) {
            if (len==0u || len>8u) return false;
            count++;
        } else if (type!=0u && type!=50u && type!=48u) return false;
        pos=(uint16_t)(pos+2u+len);
    }
    return count==1u;
}
#endif
