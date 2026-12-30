/* SPDX-License-Identifier: APSL-2.0 */
/* Pure negotiated legacy profile for the current p202 association request.
 * Input is only peer capabilities and rate IEs. No network identities or
 * frame payloads are retained. This is not a general HT/HE/MLO parser. */
#ifndef VENICE_STA1399_LEGACY_H
#define VENICE_STA1399_LEGACY_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

struct sta1399_legacy {
    uint16_t caps;
    uint8_t mode, n, rates[12];
};

/* Keep only the intersection of the local rate set and Supported Rates /
 * Extended Supported Rates reported by the selected AP after association.
 * The caller must have matched the peer, context generation, status and AID. */
static inline bool
sta1399_legacy_negotiate(struct sta1399_legacy *out, uint32_t mhz,
                         uint16_t resp_caps, bool protected_network,
                         const uint8_t *ies, size_t len)
{
    const uint8_t five[8]={12,18,24,36,48,72,96,108};
    const uint8_t two[12]={2,4,11,22,12,18,24,36,48,72,96,108};
    const bool band5=mhz>=5000u && mhz<5925u;
    const uint8_t *allowed=band5 ? five : two;
    uint8_t count=band5 ? 8u : 12u;
    unsigned reg=0u;
    bool cck=false,ofdm=false,ok=false;
    struct sta1399_legacy r={0};
    if (!out || !ies || !len || (!band5 && (mhz<2412u || mhz>2484u))) return false;
    if ((resp_caps&3u)!=1u || ((resp_caps&0x10u)!=0u)!=protected_network) return false;
    while (len) {
        if (len<2u) return false;
        uint8_t id=ies[0], n=ies[1];
        ies+=2u;len-=2u;
        if (n>len) return false;
        if (id==1u || id==50u) {
            unsigned seen=(id==1u) ? 1u : 2u;
            if ((seen & reg) || !n || (id==1u && n>8u)) return false;
            reg|=seen;
            for (unsigned j=0;j<n;j++) {
                uint8_t rate=(uint8_t)(ies[j]&0x7fu);
                unsigned a=0u;
                while(a<count && allowed[a]!=rate) a++;
                if (a==count) {
                    if (ies[j]&0x80u) return false; /* unknown basic rate */
                    continue;
                }
                if (!band5 && a<4u) cck=true;
                else ofdm=true;
                unsigned i=0;
                while(i<r.n && (r.rates[i]&0x7fu)!=rate) i++;
                if (i==r.n) {
                    if (r.n>=count) return false;
                    r.rates[r.n++]=ies[j];
                } else r.rates[i]|=(uint8_t)(ies[j]&0x80u);
                ok=true;
            }
        }
        ies+=n;len-=n;
    }
    if (!ok || !(reg&1u) || !r.n) return false;
    r.mode=band5 ? 0u : (!ofdm ? 2u : (cck ? 1u : 3u));
    r.caps=(uint16_t)(resp_caps & (band5 ? 0x0011u : 0x0431u));
    *out=r;
    return true;
}
#endif
