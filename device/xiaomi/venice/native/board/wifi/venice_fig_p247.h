/* SPDX-License-Identifier: APSL-2.0 */
/* STA scan normalization. Called under the existing table lock after the
 * ordinary validated scan parser. No packet data is retained by this helper.
 * Both frequencies must be in the configured scan set. No channel, power,
 * identity, association or security policy is added or changed here. */
#ifndef VENICE_FIG_P247_H
#define VENICE_FIG_P247_H
#include "venice_fig_scan.h"

enum p247_status {
    P247_KEEP, P247_AGREE, P247_NEIGHBOR, P247_CONFLICT, P247_INELIGIBLE
};
struct p247_result {uint8_t status,source;};
struct p247_slot { struct p247_result last; unsigned corrected; };

static inline unsigned
p247_bit(uint32_t f)
{
    if(f<2412u||f>2472u||(f-2412u)%5u) return 0;
    return 1u<<((f-2412u)/5u);
}
static inline unsigned
p247_allow16(const uint16_t *v,unsigned n,unsigned limit)
{
    unsigned r=0;
    if(!v || n>limit)return 0;
    for(unsigned i=0;i<n;i++)r|=p247_bit(v[i]);
    return r;
}
static inline unsigned
p247_allow32(const uint32_t *v,unsigned n,unsigned limit)
{
    unsigned r=0;
    if(!v || n>limit)return 0;
    for(unsigned i=0;i<n;i++)r|=p247_bit(v[i]);
    return r;
}
/* A radio listening on one 2.4 GHz channel may hear a beacon from another.
 * See Linux v6.17 net/wireless/scan.c cfg80211_get_bss_channel.
 * Ignore malformed, contradictory, non-infrastructure or off-list hints. */
static inline struct p247_result
p247_normalize(struct venice_fig_ap_parsed *ap,const uint8_t *f,unsigned n,unsigned allowed)
{
    struct p247_result r={0};
    if(!ap || !ap->valid || !f || n<36u || n>65535u || !(p247_bit(ap->freq_mhz)&allowed) ||
       ap->ie_off!=36u || ap->ie_len!=n-36u || (ap->capability&3u)!=1u ||
       (f[0]!=0x80u && f[0]!=0x50u) || (f[1]&3u) || (f[10]&1u) ||
       memcmp(f+10u,ap->bssid,6u) || memcmp(f+16u,ap->bssid,6u))return r;
    unsigned ds=0,ht=0;
    for(unsigned i=36u;i<n;) {
        if(n-i<2u){r.status=P247_CONFLICT;return r;}
        unsigned tag=f[i],sz=f[i+1];i+=2;
        if(sz>n-i){r.status=P247_CONFLICT;return r;}
        if(tag==3u || tag==61u){
            unsigned expected=tag==3u?1u:22u;
            unsigned *out=tag==3u?&ds:&ht;
            if(sz!=expected || *out || f[i]<1u || f[i]>13u){
                r.status=P247_CONFLICT;return r;
            }
            *out=f[i];
        }
        i+=sz;
    }
    r.source=(ds?1u:0u)|(ht?2u:0u);
    if(!r.source)return r;
    if(ds && ht && ds!=ht){r.status=P247_CONFLICT;return r;}
    unsigned ch=ds?ds:ht;
    uint32_t tx=venice_dot11_chan_to_freq((uint8_t)ch);
    if(!(p247_bit(tx)&allowed)){r.status=P247_INELIGIBLE;return r;}
    if(tx==ap->freq_mhz){r.status=P247_AGREE;return r;}
    ap->freq_mhz=tx;ap->ds_channel=(uint8_t)ch;
    r.status=P247_NEIGHBOR;
    return r;
}
/* Record the decision only for the updated entry. Never infer an index from
 * a failed upsert or from the order of the scan results. */
static inline void
p247_note(struct p247_slot *slots,const struct venice_fig_ap_table *tbl,
          const struct venice_fig_ap_parsed *ap,struct p247_result r,
          uint64_t now,bool inserted)
{
    for(unsigned i=0;i<VENICE_FIG_AP_TABLE_CAP;i++){
        const struct venice_fig_ap_entry *e=tbl->entries+i;
        if(!e->used||e->last_seen_ms!=now||memcmp(e->bssid,ap->bssid,6u)) continue;
        if(inserted)slots[i]=(struct p247_slot){0};
        slots[i].last=r;
        if(r.status==P247_NEIGHBOR && slots[i].corrected<65535u)slots[i].corrected++;
        return;
    }
}
#endif
